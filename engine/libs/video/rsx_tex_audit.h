/* How often a texture the write stamps trust is still hashed in full. */
#ifndef PS3RECOMP_RSX_TEX_AUDIT_H
#define PS3RECOMP_RSX_TEX_AUDIT_H

#include <stdint.h>
#include <stdlib.h>

#define RSX_TEX_AUDIT_SMALL_SPAN 16384u
#define RSX_TEX_AUDIT_MAX_FRAMES 3600

typedef struct {
    uint32_t frames;        /* never 0 */
    uint32_t main_frames;   /* 0: main memory follows frames */
    uint32_t large_frames;  /* 0: large local textures follow frames */
} rsx_tex_audit_periods;

/* A whole number of frames in 1..3600, otherwise 0. */
static inline uint32_t rsx_tex_audit_parse(const char* value)
{
    if (!value) return 0;
    char* end = NULL;
    const long frames = strtol(value, &end, 10);
    return frames > 0 && frames <= RSX_TEX_AUDIT_MAX_FRAMES && end && !*end ? (uint32_t)frames : 0;
}

static inline uint32_t rsx_tex_audit_period(const rsx_tex_audit_periods* periods, int is_main, uint32_t span)
{
    if (is_main) return periods->main_frames ? periods->main_frames : periods->frames;
    if (periods->large_frames && span > RSX_TEX_AUDIT_SMALL_SPAN) return periods->large_frames;
    return periods->frames;
}

/* The "last audit" frame that makes the next one due on a frame congruent to slot, at most period frames ahead. */
static inline uint32_t rsx_tex_audit_first(uint32_t now, uint32_t slot, uint32_t period)
{
    return now - (now - slot) % period;
}

#endif
