#pragma once
/* Controller vibration through libnx (hz_rumble.c): the devkitPro SDL2 reports "rumble no" for every Switch controller. */
#include <stdint.h>
void hz_rumble_set(int port, uint16_t lo, uint16_t hi, unsigned hold_ms);   /* any thread: stores the motors' level */
void hz_rumble_feel(float low, float low_hz, float high, float high_hz);   /* one value at once, for the start menu: 0, 0 = still */
void hz_rumble_tick(void);                                                  /* the menu thread, every 16 ms: sends it */
