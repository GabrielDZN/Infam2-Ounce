#pragma once
/* Closing the game (hz_quit.c): from the menus (SAIR DO JOGO) or HOME > Close. */
void hz_quit_request(void);         /* any thread: hz_entry.c's main loop closes the game on its next pass */
int  hz_quit_requested(void);
/* The thread that presents, before each picture: does nothing until the game is closing; then waits for the GPU
 * (idle, called once) and never returns, so nothing is on the GPU when the process ends. */
void hz_quit_present_point(void (*idle)(void));
/* Main thread, with the game's threads running: stops the pictures, lets a save finish, then finish() (clock, logs),
 * and asks the system to close the title. Never returns. */
void hz_quit_title(void (*finish)(void)) __attribute__((noreturn));
