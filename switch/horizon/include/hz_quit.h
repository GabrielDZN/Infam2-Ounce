#pragma once
/* Closing the game (hz_quit.c): from the menus (SAIR DO JOGO) or HOME > Close. */
void hz_quit_request(void);         /* any thread: hz_entry.c's main loop closes the game on its next pass */
int  hz_quit_requested(void);
/* The driver leaves memory of the heap uncached when it is abandoned, and the next start of this program gets the same heap: made plain again, with
 * nothing on the GPU. Returns how many bytes were so; left: how many still are. */
unsigned long long hz_memory_plain(unsigned long long *left);
/* The same, but this program is opened again instead of hbmenu, so it starts at its start menu. 0 = the loader cannot do that:
 * nothing was asked. hz_quit_self is main()'s argv[0], the path to open. */
int  hz_quit_restart(void);
void hz_quit_self(const char *path);
/* The thread that presents, before each picture: does nothing until the game is closing; then waits for the GPU
 * (idle, called once) and never returns, so nothing is on the GPU when the process ends. */
void hz_quit_present_point(void (*idle)(void));
/* Main thread, with the game's threads running: stops the pictures, lets a save finish, then finish() (clock, logs),
 * and asks the system to close the title. Never returns. */
void hz_quit_title(void (*finish)(void)) __attribute__((noreturn));
