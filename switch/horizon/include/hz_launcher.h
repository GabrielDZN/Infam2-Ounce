#pragma once
/* The menu shown before the game starts (hz_launcher.c), and the level of the checkpoint-286 optimisations it sets. */
void hz_launcher_early(void);   /* right after env.txt is read, before the other constructors: applies HZ_OPT */
void hz_launcher_run(void);     /* shows the menu on the text console; returns when the game should start */
