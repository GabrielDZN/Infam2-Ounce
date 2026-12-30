#pragma once
/* The performance meter (hz_perf.c), HZ_FPS_HUD=2: frame rate now, its mean and its slowest 1 % since the last changed
 * setting, each core's load, the GPU's, memory. Its own thread samples once a second. */
#include <stdint.h>
#include <hz_menu.h>
void hz_perf_start(void);
void hz_perf_reset(void);                    /* a setting changed: the mean starts again */
void hz_perf_frame(uint64_t ns, uint64_t guest_frames);   /* the presenter, each present */
void hz_perf_gpu_us(double us);              /* the renderer: GPU time of one finished frame */
void hz_perf_clocks(unsigned cpu_mhz, unsigned gpu_mhz);
int  hz_perf_view(hz_menu_view *view);       /* 1 = draw it */
