/*
 * Timing wrapper for the texture bind stage (see DELTA_TEXINCR_BENCH in test_rsx_draw_delta.c): the engine is compiled into this file with
 * the tex249 brackets replaced, so that only the bind stage (sink_bind_textures, T249E_BIND) is timed, with two TSC reads and none of the
 * sub-step timers whose own clock reads (151 ns each in the Eglantine run) were half of the "untimed" part of the bind.
 * Not part of any product build; tests/bench_tex_incr.py builds it in place of rsx_draw_engine.c.
 */
#include <stdint.h>
#include <x86intrin.h>

#include "ps3emu/ps3_ftrace.h"
#include "rsx_tex249.h"

unsigned long long g_bench_bind_ticks;

#undef TEX249_OPEN
#undef TEX249_CLOSE
#undef TEX249_TIMED
#define TEX249_OPEN(S, B, T) const uint64_t T = (B) == T249E_BIND ? (uint64_t)__rdtsc() : 0u
#define TEX249_CLOSE(S, B, T) do { if ((T) != 0u) g_bench_bind_ticks += (uint64_t)__rdtsc() - (T); } while (0)
#define TEX249_TIMED(S, B, expr) (expr)

#include "../rsx_draw_engine.c"
