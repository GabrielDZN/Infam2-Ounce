/*
 * (tex249) PS3RECOMP_VK_TEXSTATS=1: sampled counters for the per-draw texture work.
 * PS3RECOMP_VK_TEXSTATS_FRAMES=<n> (default 60): frames between the [tex249] lines.
 *
 * Off (the default), every hook is one load and one predictable branch and nothing else changes. On, exact counters
 * count every call and a draw in 64 (setup246's rate, the same LCG) is also timed step by step: ns[b] / n[b] is the
 * mean cost of bucket b over the sampled calls, calls[b] how often it ran in all. Buckets nest only where inner_mask
 * says so: an inner bucket's time is taken out of the step around it (see tex249_slot_end, tex249_lap).
 *
 * The engine (rsx_draw_engine.c) and the Vulkan backend (rsx_vulkan_backend.c) each own one tex249_state. The
 * backend's is written by whichever thread runs its draws and read by the engine's thread only once the recorder
 * has drained, so neither state needs a lock.
 *
 * TEX249_NOW is the clock; tests define it before including this file.
 */
#ifndef PS3RECOMP_RSX_TEX249_H
#define PS3RECOMP_RSX_TEX249_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TEX249_NOW
#define TEX249_NOW() ps3_ft_now()
#endif

#define TEX249_BUCKETS          16u
#define TEX249_COUNTERS         32u
#define TEX249_SAMPLE_SHIFT     26u     /* top six bits of the LCG zero: 1 draw in 64 */
#define TEX249_DEFAULT_FRAMES   60u
#define TEX249_MAX_FRAMES       36000u
#define TEX249_CLOCK_PROBES     256u
#define TEX249_SEEN_PROBES      32u
#define TEX249_LINE_BYTES       2048u

typedef enum {
    TEX249_SLOT_FAILED = 0, TEX249_SLOT_MEMO, TEX249_SLOT_PROBE, TEX249_SLOT_MISS
} tex249_slot_outcome;

typedef struct tex249_state {
    int      on;                              /* -1 not read yet, 0 off, 1 on */
    int      timing;                          /* the draw in flight is one of the sampled */
    int      outcome;                         /* tex249_slot_outcome of the lookup in flight */
    uint32_t rng;
    uint32_t report_frames, window_frames;
    uint32_t inner_mask;
    uint64_t clock_ns;                        /* one TEX249_NOW() call, measured at start */
    uint64_t inner_ns;
    uint64_t stage_t0;
    uint64_t ns[TEX249_BUCKETS];
    uint64_t n[TEX249_BUCKETS];
    uint64_t calls[TEX249_BUCKETS];
    uint64_t bytes[TEX249_BUCKETS];
    uint64_t count[TEX249_COUNTERS];
} tex249_state;

_Static_assert(TEX249_BUCKETS <= 8u * sizeof(((tex249_state*)0)->inner_mask), "inner_mask holds one bit per bucket");

#define TEX249_STATE_INIT { .on = -1, .rng = 1u }

static inline int tex249_sample(tex249_state* s)
{
    s->rng = s->rng * 1664525u + 1013904223u;
    return (s->rng >> TEX249_SAMPLE_SHIFT) == 0u;
}

static inline void tex249_reset_window(tex249_state* s)
{
    memset(s->ns, 0, sizeof s->ns);
    memset(s->n, 0, sizeof s->n);
    memset(s->calls, 0, sizeof s->calls);
    memset(s->bytes, 0, sizeof s->bytes);
    memset(s->count, 0, sizeof s->count);
    s->window_frames = 0;
}

static inline uint32_t tex249_env_frames(void)
{
    const char* text = getenv("PS3RECOMP_VK_TEXSTATS_FRAMES");
    const long value = text && *text ? atol(text) : 0;
    if (value < 1) return TEX249_DEFAULT_FRAMES;
    return value > (long)TEX249_MAX_FRAMES ? TEX249_MAX_FRAMES : (uint32_t)value;
}

static inline void tex249_init(tex249_state* s, uint32_t inner_mask)
{
    const char* text = getenv("PS3RECOMP_VK_TEXSTATS");
    s->on = text && *text && *text != '0';
    if (!s->on) return;
    s->report_frames = tex249_env_frames();
    s->inner_mask = inner_mask;
    const uint64_t first = TEX249_NOW();
    uint64_t last = first;
    for (uint32_t i = 0; i < TEX249_CLOCK_PROBES; i++) last = TEX249_NOW();
    s->clock_ns = (last - first) / TEX249_CLOCK_PROBES;
}

/* The caller has seen on > 0. */
static inline uint64_t tex249_begin(tex249_state* s, unsigned bucket)
{
    s->calls[bucket]++;
    return s->timing ? TEX249_NOW() : 0u;
}

static inline void tex249_end(tex249_state* s, unsigned bucket, uint64_t t0)
{
    if (!t0) return;
    const uint64_t dt = TEX249_NOW() - t0;
    s->ns[bucket] += dt;
    s->n[bucket]++;
    if ((s->inner_mask >> bucket) & 1u) s->inner_ns += dt;
}

/* expr evaluated once, timed into `bucket` when on. */
#define TEX249_TIMED(S, B, expr) \
    (__builtin_expect((S).on <= 0, 1) ? (expr) : __extension__ ({ \
        const uint64_t t249_ = tex249_begin(&(S), (B)); \
        __typeof__(expr) v249_ = (expr); \
        tex249_end(&(S), (B), t249_); \
        v249_; }))

#define TEX249_TIMED_BYTES(S, B, nbytes, expr) \
    (__builtin_expect((S).on <= 0, 1) ? (expr) : __extension__ ({ \
        (S).bytes[(B)] += (nbytes); \
        const uint64_t t249_ = tex249_begin(&(S), (B)); \
        __typeof__(expr) v249_ = (expr); \
        tex249_end(&(S), (B), t249_); \
        v249_; }))

/* A bracket over several statements: TEX249_OPEN(S, B, t); ...; TEX249_CLOSE(S, B, t); */
#define TEX249_OPEN(S, B, T) \
    const uint64_t T = __builtin_expect((S).on <= 0, 1) ? 0u : tex249_begin(&(S), (B))
#define TEX249_CLOSE(S, B, T) \
    do { if (__builtin_expect((T) != 0u, 0)) tex249_end(&(S), (B), (T)); } while (0)

#define TEX249_COUNT(S, C) \
    do { if (__builtin_expect((S).on > 0, 0)) (S).count[(C)]++; } while (0)
#define TEX249_COUNT_ADD(S, C, V) \
    do { if (__builtin_expect((S).on > 0, 0)) (S).count[(C)] += (V); } while (0)

/* A texture cache lookup: the time left after its inner buckets goes to the bucket of its outcome (a lookup that
 * returned no texture before reaching the cache goes to `fail`). */
static inline uint64_t tex249_slot_begin(tex249_state* s)
{
    s->inner_ns = 0;
    s->outcome = TEX249_SLOT_FAILED;
    return s->timing ? TEX249_NOW() : 0u;
}

static inline void tex249_slot_end(tex249_state* s, uint64_t t0, unsigned memo, unsigned probe, unsigned miss, unsigned fail)
{
    const unsigned bucket = s->outcome == TEX249_SLOT_MEMO ? memo : s->outcome == TEX249_SLOT_PROBE ? probe
                          : s->outcome == TEX249_SLOT_MISS ? miss : fail;
    s->calls[bucket]++;
    if (t0) {
        const uint64_t dt = TEX249_NOW() - t0;
        s->ns[bucket] += dt > s->inner_ns ? dt - s->inner_ns : 0u;
        s->n[bucket]++;
    }
    s->inner_ns = 0;
}

/* A straight run of steps: each lap charges the time since the last one (less its inner buckets) to `bucket`. */
static inline uint64_t tex249_lap(tex249_state* s, unsigned bucket, uint64_t since)
{
    const uint64_t now = TEX249_NOW();
    const uint64_t dt = now - since;
    s->ns[bucket] += dt > s->inner_ns ? dt - s->inner_ns : 0u;
    s->n[bucket]++;
    s->inner_ns = 0;
    return now;
}

/* ---- frame-stamped sets: has this key been seen in the current frame? ------------------------------------------- */
typedef struct { uint64_t key; uint32_t frame; } tex249_seen_entry;
typedef struct {
    tex249_seen_entry* entry;
    uint32_t mask, frame, used;
    uint64_t overflow;
} tex249_seen;

static inline int tex249_seen_init(tex249_seen* t, uint32_t log2_size)
{
    t->entry = (tex249_seen_entry*)calloc((size_t)1u << log2_size, sizeof *t->entry);
    t->mask = (1u << log2_size) - 1u;
    t->frame = 1u;
    t->used = 0;
    t->overflow = 0;
    return t->entry != NULL;
}

static inline void tex249_seen_free(tex249_seen* t)
{
    free(t->entry);
    memset(t, 0, sizeof *t);
}

static inline void tex249_seen_next_frame(tex249_seen* t)
{
    t->frame++;
    t->used = 0;
}

/* 1 when `key` was already added this frame. A full probe run counts an overflow and reports "new". */
static inline int tex249_seen_test_and_add(tex249_seen* t, uint64_t key)
{
    if (!t->entry) return 0;
    uint32_t i = (uint32_t)(key ^ (key >> 32)) & t->mask;
    for (uint32_t probe = 0; probe < TEX249_SEEN_PROBES; probe++, i = (i + 1u) & t->mask) {
        tex249_seen_entry* e = &t->entry[i];
        if (e->frame != t->frame) { e->key = key; e->frame = t->frame; t->used++; return 0; }
        if (e->key == key) return 1;
    }
    t->overflow++;
    return 0;
}

static inline uint64_t tex249_mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 32);
}

/* ---- the [tex249] lines -------------------------------------------------------------------------------------------- */
typedef struct { char text[TEX249_LINE_BYTES]; size_t used; } tex249_line;

static inline void tex249_addf(tex249_line* line, const char* format, ...) __attribute__((format(printf, 2, 3)));
static inline void tex249_addf(tex249_line* line, const char* format, ...)
{
    if (line->used >= sizeof line->text) return;
    va_list args;
    va_start(args, format);
    const int wrote = vsnprintf(line->text + line->used, sizeof line->text - line->used, format, args);
    va_end(args);
    if (wrote < 0) return;
    line->used += (size_t)wrote;
    if (line->used >= sizeof line->text) line->used = sizeof line->text - 1u;
}

static inline uint64_t tex249_mean_ns(const tex249_state* s, unsigned bucket)
{
    return s->n[bucket] ? s->ns[bucket] / s->n[bucket] : 0u;
}

/* The sampled mean per call times the exact calls of the window, spread over its frames: microseconds per frame. */
static inline uint64_t tex249_estimated_us_per_frame(const tex249_state* s, unsigned bucket)
{
    if (!s->n[bucket] || !s->window_frames) return 0u;
    const double total_ns = (double)s->ns[bucket] / (double)s->n[bucket] * (double)s->calls[bucket];
    return (uint64_t)(total_ns / (double)s->window_frames / 1000.0);
}

typedef uint64_t (*tex249_bucket_value)(const tex249_state* s, unsigned bucket);
static inline uint64_t tex249_value_mean_ns(const tex249_state* s, unsigned b) { return tex249_mean_ns(s, b); }
static inline uint64_t tex249_value_us_per_frame(const tex249_state* s, unsigned b) { return tex249_estimated_us_per_frame(s, b); }
static inline uint64_t tex249_value_samples(const tex249_state* s, unsigned b) { return s->n[b]; }
static inline uint64_t tex249_value_calls(const tex249_state* s, unsigned b) { return s->calls[b]; }
static inline uint64_t tex249_value_kib(const tex249_state* s, unsigned b) { return s->bytes[b] / 1024u; }

static inline void tex249_add_bucket_list(tex249_line* line, const char* label, const tex249_state* s, unsigned count,
                                          tex249_bucket_value value)
{
    tex249_addf(line, " %s=", label);
    for (unsigned b = 0; b < count; b++)
        tex249_addf(line, "%s%llu", b ? "/" : "", (unsigned long long)value(s, b));
}

/* "[tex249] frame=F win=W clk=Cns names=a/b/.. us=../.. mean_ns=.. n=.. calls=.. kib=..": us is per frame (estimate),
 * mean_ns per call, n the sampled calls behind the mean, calls the exact calls over the window, kib the bytes the
 * bucket worked on (hashed or uploaded) over the window. */
static inline void tex249_format_timing(tex249_line* line, const tex249_state* s, const char* tag, uint32_t frame,
                                        const char* const* names, unsigned count)
{
    line->used = 0;
    line->text[0] = '\0';
    tex249_addf(line, "[%s] frame=%u win=%u clk=%lluns names=", tag, frame, s->window_frames, (unsigned long long)s->clock_ns);
    for (unsigned b = 0; b < count; b++) tex249_addf(line, "%s%s", b ? "/" : "", names[b]);
    tex249_add_bucket_list(line, "us", s, count, tex249_value_us_per_frame);
    tex249_add_bucket_list(line, "mean_ns", s, count, tex249_value_mean_ns);
    tex249_add_bucket_list(line, "n", s, count, tex249_value_samples);
    tex249_add_bucket_list(line, "calls", s, count, tex249_value_calls);
    tex249_add_bucket_list(line, "kib", s, count, tex249_value_kib);
}

/* "[tex249] counts frame=F win=W names=a/b/.. v=.. per_frame=..": the window's exact totals and their per-frame averages
 * (rounded; a level such as `entries` is summed once a frame, so read it from per_frame). */
static inline void tex249_format_counts(tex249_line* line, const tex249_state* s, const char* tag, const char* kind,
                                        uint32_t frame, const char* const* names, unsigned count)
{
    line->used = 0;
    line->text[0] = '\0';
    tex249_addf(line, "[%s] %s frame=%u win=%u names=", tag, kind, frame, s->window_frames);
    for (unsigned c = 0; c < count; c++) tex249_addf(line, "%s%s", c ? "/" : "", names[c]);
    tex249_addf(line, " v=");
    for (unsigned c = 0; c < count; c++) tex249_addf(line, "%s%llu", c ? "/" : "", (unsigned long long)s->count[c]);
    const uint64_t frames = s->window_frames ? s->window_frames : 1u;
    tex249_addf(line, " per_frame=");
    for (unsigned c = 0; c < count; c++)
        tex249_addf(line, "%s%llu", c ? "/" : "", (unsigned long long)((s->count[c] + frames / 2u) / frames));
}

#endif
