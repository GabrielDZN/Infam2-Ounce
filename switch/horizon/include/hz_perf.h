#pragma once
/* The performance meter (hz_perf.c), HZ_FPS_HUD. Simple: frames a second. Medium: also the frame time and how long this
 * session is. Full: frame rate now, its mean and its slowest 1 % since the last changed
 * setting, each core's load, the GPU's, memory. Its own thread samples once a second. */
#include <stdint.h>
#include <hz_menu.h>
void hz_perf_start(void);
void hz_perf_reset(void);                    /* a setting changed: the mean starts again */
void hz_perf_frame(uint64_t ns, uint64_t guest_frames);   /* the presenter, each present */
void hz_perf_gpu_us(double us, unsigned draws);   /* the renderer: GPU time and draws of one finished frame */
typedef struct { uint64_t ns, frames, draws; } hz_gpu_sum;
hz_gpu_sum hz_perf_gpu_sum(void);              /* of all finished frames so far */
void hz_perf_clocks(unsigned cpu_mhz, unsigned gpu_mhz);
void hz_perf_clocks_get(unsigned *cpu_mhz, unsigned *gpu_mhz);
typedef struct { uint64_t idle[8], at[8]; } hz_core_times;   /* zeroed at first */
void hz_perf_cores(hz_core_times *k, int busy[8]);   /* each core's load since the last call with the same k; -1 = unknown */
enum { HZ_TASK_SLOTS = 160 };
typedef struct { uint64_t was[HZ_TASK_SLOTS], at; uint32_t known; } hz_task_times;   /* zeroed at first */
void hz_perf_tasks(hz_task_times *k, int load[3]);   /* the busiest main, draw and Vulkan thread, in % of a core since the last call with the same k */
int  hz_perf_view(hz_menu_view *view);       /* 1 = draw it */
