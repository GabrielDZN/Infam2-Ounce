#pragma once
/* HZ_DEV=1 in env.txt, or a file dev.txt beside it: the test tools too (the 60 s log, the build's own switches in the start menu). Without it, what a
 * player gets: the diary always on, and none of that to choose. */
int hz_dev(void);
/* The menu shown before the game starts (hz_launcher.c), and the level of the checkpoint-286 optimisations it sets. */
void hz_launcher_early(void);   /* right after env.txt is read, before the other constructors: applies HZ_OPT */
int hz_launcher_run(int wait);  /* shows the menu on the console's screen; 1 = start the game, 0 = leave. wait: it never starts by itself */
void hz_launcher_plain(const char *why);   /* what was asked for cannot run above 720p this time; why: the player reads it (hz_lang.c) */
