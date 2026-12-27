#ifndef EDGE223_TRACE_H
#define EDGE223_TRACE_H

#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* Per-worker, elapsed monotonic time. The 0x5740 driver covers one segment,
 * including its native calls, publication, lifted code and any preemption.
 * Snapshot time is part of skin time. Wire bytes describe the logical item,
 * not traffic after resident reuse. */
enum { EDGE241_GROUP = 128, EDGE241_WINDOW = 8192 };
enum { EDGE241_SKIN, EDGE241_XF, EDGE241_CULL, EDGE241_DEC, EDGE241_ENC, EDGE241_IDX, EDGE241_KERNELS };
typedef unsigned long long Edge241U64;

/* Split of the segment time the kernel timers above do not see. The generated
 * 0x5740 driver opens a span around each call out to a lifted function and
 * around each DMA command and tag wait; whatever lies between two spans is
 * body time (the generated code itself). Each span records wall time and, where
 * the platform offers it, the CPU time of the thread (wall minus CPU is time
 * spent descheduled or blocked). A call out also records the wall time of the
 * callee and its drain alone, so span minus inner is the register round trip.
 * The clocks are read only inside a sampled segment. */
enum {
    EDGE254_BONES, EDGE254_BLEND, EDGE254_FORMAT, EDGE254_INDEX_PUT, EDGE254_ENCODE, EDGE254_VERTEX_PUT,
    EDGE254_COMMAND_BUILD, EDGE254_DECODE, EDGE254_SKIN, EDGE254_INDEX, EDGE254_A798, EDGE254_DMA_COMMAND, EDGE254_TAG_WAIT,
    EDGE254_SLOTS
};
typedef struct { Edge241U64 wall, cpu, inner, calls; } Edge254Slot;
typedef struct {
    Edge254Slot slot[EDGE254_SLOTS];
    Edge241U64 body_wall, body_cpu, segment_cpu, spans, inner_pairs;
} Edge254Total;
typedef struct {
    Edge241U64 chain_wall, chain_cpu, open_wall, open_cpu, inner_wall, begin_cpu;
    int cpu_on;
} Edge254Chain;

/* Per stage of a publication: wall and thread CPU time between two stamps, summed over the sampled segments of a window. */
enum {
    EDGE256_HEADER, EDGE256_SNAPSHOT, EDGE256_RESTORE, EDGE256_PROBE, EDGE256_ALLOC, EDGE256_UPLOAD, EDGE256_COMMIT, EDGE256_LINK,
    EDGE256_STAMP, EDGE256_STAGES
};
typedef struct { Edge241U64 wall, cpu; } Edge256Stamp;
typedef struct {
    Edge241U64 stage_wall[EDGE256_STAGES], stage_cpu[EDGE256_STAGES], total_wall, total_cpu;
    Edge241U64 wait_wall, wait_cpu, hold_wall, hold_cpu, cells, overwrite, tag, insert, bounds, invalidate, after;
    Edge241U64 commits, overwrites, overwrite_hits, cell_skips, staged;
    unsigned publishes, resident_stores, ring_allocations;
} Edge256Total;

typedef struct {
    Edge241U64 start, selected_at, elapsed, maximum, kernel[EDGE241_KERNELS], snapshot, publication;
    Edge241U64 mesh, fill, stage, restore, wire;
    unsigned segments, samples, published, lazy, retry;
    Edge254Total split;
    Edge256Total publish_split;
} Edge241Window;
typedef struct {
    Edge241Window window;
    Edge254Chain chain;
    unsigned id, random, choice;
    int sampling;
} Edge241Worker;

static int g_edge241_enabled;
static _Thread_local Edge241Worker t_edge241;

#if defined(__SWITCH__)
extern uint64_t hz_draw_thread_cpu_ns(void) __attribute__((weak));
#endif

/* CPU time of the calling thread in ns; 0 when the platform has no such clock. */
static inline Edge241U64 edge254_native_cpu_ns(void)
{
#if defined(__SWITCH__)
    if (!hz_draw_thread_cpu_ns) return 0;
    const uint64_t ns = hz_draw_thread_cpu_ns();
    return ns == UINT64_MAX ? 0 : (Edge241U64)ns;
#elif defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return 0;
    return (Edge241U64)t.tv_sec * 1000000000ull + (Edge241U64)t.tv_nsec;
#else
    return 0;
#endif
}
#ifndef EDGE254_CPU_CLOCK
#define EDGE254_CPU_CLOCK() edge254_native_cpu_ns()
#endif

static inline unsigned edge241_id(void)
{
    static unsigned threads;
    if (!t_edge241.id) t_edge241.id = __atomic_add_fetch(&threads, 1, __ATOMIC_RELAXED);
    return t_edge241.id;
}

static inline Edge241U64 edge241_timer(void)
{
    return unlikely(t_edge241.sampling) ? em_clock_ns() : 0;
}

/* The span functions take the state they update, so the overhead calibration
 * can run them against scratch state. A span opens after the CPU read and
 * closes before it: the CPU clock's own cost then falls into body time, not
 * into the wall time of the span. */
static inline void edge254_chain_begin(Edge254Chain *c, Edge241U64 wall)
{
    c->begin_cpu = EDGE254_CPU_CLOCK();
    c->cpu_on = c->begin_cpu != 0;
    c->chain_wall = wall;
    c->chain_cpu = c->begin_cpu;
}

static inline void edge254_span_open(Edge254Total *t, Edge254Chain *c)
{
    const Edge241U64 cpu = c->cpu_on ? EDGE254_CPU_CLOCK() : 0;
    const Edge241U64 wall = em_clock_ns();
    t->body_wall += wall - c->chain_wall;
    t->body_cpu += cpu - c->chain_cpu;
    c->open_wall = wall;
    c->open_cpu = cpu;
}

static inline void edge254_span_close(Edge254Total *t, Edge254Chain *c, unsigned slot)
{
    const Edge241U64 wall = em_clock_ns();
    const Edge241U64 cpu = c->cpu_on ? EDGE254_CPU_CLOCK() : 0;
    Edge254Slot *s = &t->slot[slot];
    s->wall += wall - c->open_wall;
    s->cpu += cpu - c->open_cpu;
    s->calls++;
    t->spans++;
    c->chain_wall = wall;
    c->chain_cpu = cpu;
}

static inline void edge254_inner_open(Edge254Chain *c) { c->inner_wall = em_clock_ns(); }

static inline void edge254_inner_close(Edge254Total *t, Edge254Chain *c, unsigned slot)
{
    t->slot[slot].inner += em_clock_ns() - c->inner_wall;
    t->inner_pairs++;
}

static inline void edge254_chain_end(Edge254Total *t, Edge254Chain *c)
{
    const Edge241U64 wall = em_clock_ns();
    const Edge241U64 cpu = c->cpu_on ? EDGE254_CPU_CLOCK() : 0;
    t->body_wall += wall - c->chain_wall;
    t->body_cpu += cpu - c->chain_cpu;
    t->segment_cpu += cpu - c->begin_cpu;
}

static inline void edge254_open(void) { edge254_span_open(&t_edge241.window.split, &t_edge241.chain); }
static inline void edge254_close(unsigned slot) { edge254_span_close(&t_edge241.window.split, &t_edge241.chain, slot); }
static inline void edge254_inner_begin(void) { edge254_inner_open(&t_edge241.chain); }
static inline void edge254_inner_end(unsigned slot) { edge254_inner_close(&t_edge241.window.split, &t_edge241.chain, slot); }

/* The CPU stamp comes first: the clock's own cost then falls into the stage that ends here, never into the wall time before it. */
static inline Edge256Stamp edge256_stamp(int cpu_on)
{
    Edge256Stamp s;
    s.cpu = cpu_on ? EDGE254_CPU_CLOCK() : 0;
    s.wall = em_clock_ns();
    return s;
}

static inline void edge256_lap(Edge256Total *t, Edge256Stamp *since, unsigned stage, int cpu_on)
{
    const Edge256Stamp now = edge256_stamp(cpu_on);
    t->stage_wall[stage] += now.wall - since->wall;
    t->stage_cpu[stage] += now.cpu - since->cpu;
    *since = now;
}

static inline void edge256_lap_window(Edge256Stamp *since, unsigned stage)
{
    edge256_lap(&t_edge241.window.publish_split, since, stage, t_edge241.chain.cpu_on);
}

/* Cost of one empty lap (two stamps and the accumulation), measured on scratch state once per thread. */
typedef struct { Edge241U64 lap_wall, lap_cpu, clock_wall; } Edge256Overhead;

static NOINL Edge256Overhead edge256_overhead(int cpu_on)
{
    static _Thread_local Edge256Overhead cached;
    static _Thread_local int measured;
    if (measured) return cached;
    enum { REPEATS = 256 };
    Edge256Total scratch = {0};
    Edge256Stamp mark = edge256_stamp(cpu_on);
    const Edge241U64 started = em_clock_ns();
    for (unsigned i = 0; i < REPEATS; i++) edge256_lap(&scratch, &mark, EDGE256_HEADER, cpu_on);
    const Edge241U64 ended = em_clock_ns();
    const Edge241U64 clocks_started = em_clock_ns();
    volatile Edge241U64 sink = 0;
    for (unsigned i = 0; i < REPEATS; i++) sink += em_clock_ns();
    const Edge241U64 clocks_ended = em_clock_ns();
    cached.lap_wall = (ended - started) / REPEATS;
    cached.lap_cpu = scratch.stage_cpu[EDGE256_HEADER] / REPEATS;
    cached.clock_wall = (clocks_ended - clocks_started) / REPEATS;
    measured = 1;
    return cached;
}

/* The generated driver reads the sampling flag once into a local, then guards each hook with it. */
#define K254_FLAG() (unlikely(t_edge241.sampling) ? 1 : 0)
#define K254_OPEN(flag) do { if (unlikely(flag)) edge254_open(); } while (0)
#define K254_CLOSE(flag, slot) do { if (unlikely(flag)) edge254_close(slot); } while (0)
#define K254_INNER_BEGIN(flag) do { if (unlikely(flag)) edge254_inner_begin(); } while (0)
#define K254_INNER_END(flag, slot) do { if (unlikely(flag)) edge254_inner_end(slot); } while (0)

/* Jitter within each group so a repeating mesh order cannot always select the
 * same phase. Start each native call afresh, including after a displaced job. */
static inline void edge241_begin(void)
{
    Edge241Worker *w = &t_edge241;
    Edge241Window *s = &w->window;
    if (w->sampling) *s = (Edge241Window){0};  /* prior sample never returned */
    if (!s->segments) {
        s->start = em_clock_ns();
        if (!w->random) w->random = edge241_id();
    }
    const unsigned phase = s->segments % EDGE241_GROUP;
    if (!phase) {
        w->random = w->random * 1664525u + 1013904223u;
        w->choice = (unsigned)(((uint64_t)w->random * EDGE241_GROUP) >> 32);
    }
    w->sampling = phase == w->choice;
    if (w->sampling) {
        s->selected_at = em_clock_ns();
        edge254_chain_begin(&w->chain, s->selected_at);
    }
}

typedef struct { Edge241U64 span_wall, span_cpu, inner_wall; } Edge254Overhead;

/* Cost of one empty span and one empty inner pair, measured on scratch state once per thread. */
static NOINL Edge254Overhead edge254_overhead(void)
{
    static _Thread_local Edge254Overhead cached;
    static _Thread_local int measured;
    if (measured) return cached;
    enum { REPEATS = 64 };
    Edge254Total scratch = {0};
    Edge254Chain chain = {0};
    edge254_chain_begin(&chain, em_clock_ns());
    const Edge241U64 span_started = em_clock_ns();
    for (unsigned i = 0; i < REPEATS; i++) {
        edge254_span_open(&scratch, &chain);
        edge254_span_close(&scratch, &chain, 0);
    }
    const Edge241U64 span_ended = em_clock_ns();
    const Edge241U64 inner_started = span_ended;
    for (unsigned i = 0; i < REPEATS; i++) {
        edge254_inner_open(&chain);
        edge254_inner_close(&scratch, &chain, 0);
    }
    const Edge241U64 inner_ended = em_clock_ns();
    cached.span_wall = (span_ended - span_started) / REPEATS;
    cached.span_cpu = scratch.slot[0].cpu / REPEATS;
    cached.inner_wall = (inner_ended - inner_started) / REPEATS;
    measured = 1;
    return cached;
}

static const char *const edge254_slot_name[EDGE254_SLOTS] = {
    "bones", "blend", "format", "index_put", "encode", "vertex_put", "command_build", "decode", "skin", "index", "a798",
    "dma_command", "tag_wait"
};

static NOINL void edge254_report(const Edge241Window *s)
{
    const Edge254Total *t = &s->split;
    Edge241U64 sum = t->body_wall;
    for (unsigned i = 0; i < EDGE254_SLOTS; i++) sum += t->slot[i].wall;
    const Edge254Overhead ovh = edge254_overhead();
    fprintf(stderr, "[edge254] id=%u samples=%u cpu=%d segment_ns=%llu segment_cpu_ns=%llu sum_ns=%llu body_ns=%llu body_cpu_ns=%llu"
            " spans=%llu inner_pairs=%llu ovh_span_ns=%llu ovh_span_cpu_ns=%llu ovh_inner_ns=%llu",
            edge241_id(), s->samples, t->segment_cpu != 0, s->elapsed, t->segment_cpu, sum, t->body_wall, t->body_cpu,
            t->spans, t->inner_pairs, ovh.span_wall, ovh.span_cpu, ovh.inner_wall);
    for (unsigned i = 0; i < EDGE254_SLOTS; i++)
        fprintf(stderr, " %s_ns=%llu %s_cpu_ns=%llu %s_inner_ns=%llu %s_n=%llu", edge254_slot_name[i], t->slot[i].wall,
                edge254_slot_name[i], t->slot[i].cpu, edge254_slot_name[i], t->slot[i].inner, edge254_slot_name[i], t->slot[i].calls);
    fputc('\n', stderr);
}

/* The publish mode of the Edge table (0 locked, 1 append, 2 append checked against the locked table); -1 where the table is not linked. */
#ifdef SPU_EDGE_GPU_H
#define EDGE256_PUBLISH_MODE() spu_egpu_publish_mode()
#else
#define EDGE256_PUBLISH_MODE() (-1)
#endif

static const char *const edge256_stage_name[EDGE256_STAGES] = {
    "header", "snapshot", "restore", "probe", "alloc", "upload", "commit", "link", "stamp"
};

static NOINL void edge256_report(const Edge241Window *s)
{
    const Edge256Total *t = &s->publish_split;
    const int cpu_on = t->total_cpu != 0;
    const Edge256Overhead ovh = edge256_overhead(cpu_on);
    fprintf(stderr, "[edge256] id=%u publishes=%u cpu=%d total_ns=%llu total_cpu_ns=%llu ovh_lap_ns=%llu ovh_lap_cpu_ns=%llu ovh_clock_ns=%llu"
            " resident_stores=%u ring_allocations=%u commits=%llu wait_ns=%llu wait_cpu_ns=%llu hold_ns=%llu hold_cpu_ns=%llu"
            " cells_ns=%llu overwrite_ns=%llu tag_ns=%llu insert_ns=%llu bounds_ns=%llu invalidate_ns=%llu after_ns=%llu"
            " overwrites=%llu overwrite_hits=%llu cell_skips=%llu staged=%llu",
            edge241_id(), t->publishes, cpu_on, t->total_wall, t->total_cpu, ovh.lap_wall, ovh.lap_cpu, ovh.clock_wall,
            t->resident_stores, t->ring_allocations, t->commits, t->wait_wall, t->wait_cpu, t->hold_wall, t->hold_cpu,
            t->cells, t->overwrite, t->tag, t->insert, t->bounds, t->invalidate, t->after,
            t->overwrites, t->overwrite_hits, t->cell_skips, t->staged);
    for (unsigned i = 0; i < EDGE256_STAGES; i++)
        fprintf(stderr, " %s_ns=%llu %s_cpu_ns=%llu", edge256_stage_name[i], t->stage_wall[i], edge256_stage_name[i], t->stage_cpu[i]);
    fprintf(stderr, " pub_mode=%d", EDGE256_PUBLISH_MODE());
    fputc('\n', stderr);
}

static NOINL void edge241_report(Edge241Window *s)
{
    fprintf(stderr, "[edge241] id=%u start_ns=%llu tick_ns=%llu segments=%u samples=%u"
            " segment_ns=%llu max_ns=%llu dec_ns=%llu skin_ns=%llu idx_ns=%llu enc_ns=%llu xf_ns=%llu cull_ns=%llu"
            " snap_ns=%llu pub_ns=%llu mesh_B=%llu fill_B=%llu stage_B=%llu restore_B=%llu wire_B=%llu"
            " pub=%u lazy=%u retry=%u\n",
            edge241_id(), s->start, (Edge241U64)em_clock_ns(), s->segments, s->samples,
            s->elapsed, s->maximum, s->kernel[EDGE241_DEC], s->kernel[EDGE241_SKIN], s->kernel[EDGE241_IDX],
            s->kernel[EDGE241_ENC], s->kernel[EDGE241_XF], s->kernel[EDGE241_CULL], s->snapshot, s->publication,
            s->mesh, s->fill, s->stage, s->restore, s->wire, s->published, s->lazy, s->retry);
    if (s->split.spans) edge254_report(s);
    if (s->publish_split.publishes) edge256_report(s);
    *s = (Edge241Window){0};
}

static inline void edge241_end(void)
{
    Edge241Window *s = &t_edge241.window;
    if (t_edge241.sampling) {
        const Edge241U64 elapsed = em_clock_ns() - s->selected_at;
        t_edge241.sampling = 0;
        edge254_chain_end(&s->split, &t_edge241.chain);
        s->samples++;
        s->elapsed += elapsed;
        if (elapsed > s->maximum) s->maximum = elapsed;
    }
    if (++s->segments == EDGE241_WINDOW) edge241_report(s);
}
#endif
