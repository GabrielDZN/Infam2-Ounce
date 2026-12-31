/* A clock for the characters' thinking (char_clock.cpp, character_brain.cpp) on the Switch, where the engine has no world clock
 * (switch_host.cpp: wc_on is 0, everything is due every frame). Only the behaviour 0x314E04 goes by it: walking, poses and
 * drawing stay at every frame, so nothing is seen to step and nothing needs blending. Main thread only. */
#pragma once
#include <stdint.h>
bool  people_clock_on(void);                         /* HZ_FAR_PEOPLE is not "sempre" */
int   people_due(uint32_t entity, float* dt);        /* asked once a frame for each (char_clock.cpp person()) */
void  people_busy(uint32_t entity, float seconds);   /* every frame for this long */
void  people_enter(float dt);                        /* until people_leave the game clock's frame length reads dt. No nesting */
void  people_leave(void);
/* what char_clock and character_brain ask of the world clock. "Not below 30 Hz" is every frame here: the game runs at 30 to 60 */
#define wc_due     people_due
#define wc_promote people_busy
#define wc_steady  people_busy
#define wc_enter   people_enter
#define wc_leave   people_leave
