#pragma once
/* The menu shown before the game starts (hz_launcher.c), and the level of the checkpoint-286 optimisations it sets. */
void hz_launcher_early(void);   /* right after env.txt is read, before the other constructors: applies HZ_OPT */
int hz_launcher_run(int wait);  /* shows the menu on the console's screen; 1 = start the game, 0 = leave. wait: it never starts by itself */
