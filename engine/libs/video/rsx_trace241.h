/* One clock owner's interval, closed just before the playlog snapshot.
 * Visibility of a PUT is a timestamp, not proof the FIFO is runnable. */
#pragma once
#include <stdint.h>

enum rsx241_phase {
    RSX241_NONE, RSX241_SETUP, RSX241_BACKEND, RSX241_UPLOAD, RSX241_RECORD,
    RSX241_PHASES
};

typedef struct {
    uint64_t start, cpu_start, drain, lock, check, idle, wake, ready;
    uint64_t max_idle, max_idle_end, window, submit, limit, log;
    uint64_t last_work, silence, silence_end, bytes;
    uint64_t mark, stages[RSX241_PHASES];
    unsigned polls, puts, drains, busy, draws, sampled, rng;
    int was_ready;
    unsigned reason, checked_gen, pending_gen, wait_pending;
    uint64_t by_reason[3];
    unsigned polled[3], resumed[3], progressed[3], new_put[3];
    enum rsx241_phase phase;
} rsx241_state;

extern _Thread_local rsx241_state rsx241;

/* Bound the longest stretch between drains that advanced the byte counter.
 * The right edge is the next such drain's entry, or backend present entry. */
static inline void rsx241_close_gap(rsx241_state *s, uint64_t end)
{
    const uint64_t begin = s->last_work ? s->last_work : s->start;
    if (end > begin && end - begin > s->silence) {
        s->silence = end - begin;
        s->silence_end = end;
    }
}

static inline void rsx241_check(rsx241_state *s, uint64_t now, int ready)
{
    s->check = now;
    s->was_ready = ready;
}

static inline void rsx241_resume(rsx241_state *s, uint64_t now, uint64_t put)
{
    const uint64_t checked = s->check;
    s->check = 0;
    if (!checked || now < checked) return;
    if (s->was_ready) {
        s->ready += now - checked;
        return;
    }
    ++s->polls;
    ++s->polled[s->reason];
    s->by_reason[s->reason] += now - checked;
    s->pending_gen = s->checked_gen;
    s->wait_pending = 1;
    uint64_t end = now;
    if (put && put <= now) {
        ++s->puts;
        end = put < checked ? checked : put;
        s->wake += now - end;
    }
    s->idle += end - checked;
    if (end - checked > s->max_idle) {
        s->max_idle = end - checked;
        s->max_idle_end = end;
    }
}

static inline long long rsx241_cpu_delta(uint64_t a, uint64_t b, uint64_t wall)
{
    if (!a || b == UINT64_MAX || b <= a || b - a > wall + 1000000u) return -1;
    return (long long)((b-a)/1000);
}

/* A sample stays on its calling thread. The draw engine normally runs on
 * the frame clock. Activity delegated to a recording worker isn't double
 * counted. An early return closes the last reached stage at sink exit. */
static inline void rsx241_mark(rsx241_state *s, uint64_t now, enum rsx241_phase next)
{
    if (s->phase != RSX241_NONE && now >= s->mark)
        s->stages[s->phase] += now - s->mark;
    s->phase = next;
    s->mark = now;
}

static inline int rsx241_sample(rsx241_state *s)
{
    if (!s->start) return 0;
    ++s->draws;
    s->rng = s->rng * 1664525u + 1013904223u;
    if (s->rng >> 28) return 0; /* 1/16, avoid locking to periodic draw order */
    ++s->sampled;
    return 1;
}

#define RSX241_STAGE(next) do { \
    if (__builtin_expect(rsx241.phase != RSX241_NONE, 0)) \
        rsx241_mark(&rsx241, ps3_ft_now(), (next)); \
} while (0)
