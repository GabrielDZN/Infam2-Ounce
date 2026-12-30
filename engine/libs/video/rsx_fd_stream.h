/* PS3_FD_STREAM: which draws take the short tail for streamed or Edge-job vertices (rsx_draw_fast.inc). */
#ifndef PS3RECOMP_RSX_FD_STREAM_H
#define PS3RECOMP_RSX_FD_STREAM_H

enum {
    RSX_FDS_TAKE, RSX_FDS_OFF, RSX_FDS_DIAG, RSX_FDS_WIDE, RSX_FDS_VERIFY, RSX_FDS_REPLAY, RSX_FDS_PAUSE,
    RSX_FDS_NOT_INDEXED, RSX_FDS_RESIDENT_VERTICES, RSX_FDS_NO_RANGE, RSX_FDS_HUD, RSX_FDS_SKIP_FP, RSX_FDS_ICACHE,
    RSX_FDS_N
};

typedef struct {
    int mode;              /* PS3_FD_STREAM: 0 off, 1 on, 2 verify */
    int fast_on;           /* the repeated-draw fast path is on (PS3RECOMP_ENG_FASTDRAW, no diagnostics it lists) */
    int diagnostics;       /* a draw-body diagnostic is on */
    int wide;              /* a wide picture after the composite: placement depends on the vertices */
    int fastdraw_verify;   /* PS3RECOMP_ENG_FASTDRAW_VERIFY owns the recording table */
    int replay;
    int paused;
    int indexed;
    int resident_vertices;
    int ranged_constants;
    int hud_split;
    int skip_fp;
    int icache_mismatch;   /* the whole tail must drop the draw */
} rsx_fds_input;

static inline int rsx_fds_decide(const rsx_fds_input* in)
{
    if (in->mode <= 0 || !in->fast_on) return RSX_FDS_OFF;
    if (in->diagnostics) return RSX_FDS_DIAG;
    if (in->wide) return RSX_FDS_WIDE;
    if (in->fastdraw_verify) return RSX_FDS_VERIFY;
    if (in->replay) return RSX_FDS_REPLAY;
    if (in->paused) return RSX_FDS_PAUSE;
    if (!in->indexed) return RSX_FDS_NOT_INDEXED;
    if (in->resident_vertices) return RSX_FDS_RESIDENT_VERTICES;
    if (!in->ranged_constants) return RSX_FDS_NO_RANGE;
    if (in->hud_split) return RSX_FDS_HUD;
    if (in->skip_fp) return RSX_FDS_SKIP_FP;
    if (in->icache_mismatch) return RSX_FDS_ICACHE;
    return RSX_FDS_TAKE;
}

static inline const char* rsx_fds_reason_name(int reason)
{
    static const char* const names[RSX_FDS_N] = {
        "taken", "off", "diagnostics", "wide", "fastdraw-verify", "replay", "pause", "not-indexed",
        "resident-vertices", "no-constant-range", "hud-split", "skip-fp", "index-cache" };
    return reason >= 0 && reason < RSX_FDS_N ? names[reason] : "?";
}
#endif
