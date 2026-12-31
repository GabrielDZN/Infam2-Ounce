#pragma once
/* The player's screenshot (hz_shot.c): the finished picture, overlay and all, copied from the GPU's memory at the resolution
 * that goes to the screen, as a PNG without loss: prints/<date>-<time>-<mode>.png. ZL and ZR alone, held for a second. */
void hz_shot_take(void);                           /* any thread, returns at once */
int  hz_shot_banner(char *text, unsigned size);    /* for the bottom of the screen: 0 = nothing, 1 = at work, 2 = done */
