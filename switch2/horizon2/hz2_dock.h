/* Switch 2 in the hands with the GPU at the rate the dock gives it, while external power is connected (hz2_dock.c). */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum { HZ2_DOCK_OFF, HZ2_DOCK_ASKING, HZ2_DOCK_ON, HZ2_DOCK_REFUSED };
typedef struct { int state; unsigned gpu_mhz, cpu_mhz, cpu_set_mhz, celsius, battery; int charging, cable; } hz2_dock_info;   /* cpu: measured; battery: thousandths of a percent, 0 = unknown; charging: 0 = the charge falls, -1 = unknown; cable: external power is in, -1 = unknown */

void hz2_dock_calm(void);                    /* as the port opens, before the CPU is set: GPU and memory down to the handheld rates if something left them above */
void hz2_dock_start(void);                   /* once the game shows a picture; returns at once: a thread of its own talks to the console */
void hz2_dock_get(hz2_dock_info *out);
int  hz2_dock_banner(char *text, unsigned size);   /* 1 = say this at the bottom of the screen for now */
int  hz2_dock_cable(void);                    /* 1 = a power cable is in, 0 = none, -1 = the console does not say */
void hz2_dock_restore(void);                 /* back to the hand-held rate; before hz2_clocks_restore */

#ifdef __cplusplus
}
#endif
