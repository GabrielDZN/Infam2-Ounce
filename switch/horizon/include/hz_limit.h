#pragma once
/* What holds the frame rate back right now, for the meter (hz_perf.c). Plain C, tested on a PC (switch/tests/test_limit.c).
 * A core's load says little: the busiest threads hop between cores, so one can use 95 % of a core's time while no core
 * looks full. The loads here are per thread, over the last second, 100 = one whole core. */
enum { HZ_LIMIT_NONE, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_CPU_DRAW, HZ_LIMIT_CPU_RECORD, HZ_LIMIT_GPU, HZ_LIMIT_CAP };

/* fps_cap 0 = no cap; gpu_pct -1 = unknown. The cap and GPU rules are those of hz_capture.c's limit_of. */
static inline int hz_limit_of(double fps, double fps_cap, int gpu_pct, int main_pct, int draw_pct, int record_pct)
{
    if (fps_cap > 0 && fps >= fps_cap - 1.0) return HZ_LIMIT_CAP;
    if (gpu_pct >= 88) return HZ_LIMIT_GPU;
    if (main_pct < 80 && draw_pct < 80 && record_pct < 80) return HZ_LIMIT_NONE;
    return main_pct >= draw_pct && main_pct >= record_pct ? HZ_LIMIT_CPU_MAIN : draw_pct >= record_pct ? HZ_LIMIT_CPU_DRAW : HZ_LIMIT_CPU_RECORD;
}

/* Against flicker: a new answer is shown once it came twice in a row. */
typedef struct { int shown, next; } hz_limit_hold;
static inline int hz_limit_steady(hz_limit_hold *h, int now)
{
    if (now == h->next) h->shown = now;
    h->next = now;
    return h->shown;
}
