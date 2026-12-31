/* Switch 2 in the hands with the GPU at the rate the dock gives it ("modo D", hz2_dock.c). */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum { HZ2_DOCK_OFF, HZ2_DOCK_ASKING, HZ2_DOCK_ON, HZ2_DOCK_REFUSED };
typedef struct { int state; unsigned gpu_mhz, cpu_mhz, cpu_set_mhz, celsius, battery; int charging; } hz2_dock_info;   /* cpu: measured; battery: thousandths of a percent, 0 = unknown; charging: 0 = the charge falls, -1 = unknown */

void hz2_dock_toggle(void);                  /* any thread, returns at once: a thread of its own talks to the console */
void hz2_dock_auto(void);                    /* HZ_DOCK_AUTO=1: on by itself, once a run */
void hz2_dock_get(hz2_dock_info *out);
int  hz2_dock_banner(char *text, unsigned size);   /* 1 = say this at the bottom of the screen for now */
int  hz2_dock_cable(void);                    /* 1 = a power cable is in, 0 = none, -1 = the console does not say */
void hz2_dock_restore(void);                 /* back to the hand-held rate; before hz2_clocks_restore */

#ifdef __cplusplus
}
#endif
