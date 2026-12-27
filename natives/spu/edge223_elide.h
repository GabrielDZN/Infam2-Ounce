/* PS3_EDGE_PUT_ELIDE (0 off, 1 elide, 2 check). A published item's vertex PUT carries its stamp where the vertexes would start and the LS's
 * leftovers after it; a draw takes the item or has it materialized before it reads any of those bytes. So only the stamp and the bytes
 * past the vertexes have to reach guest memory: eg_put arms the dead part of the PUT, the copy asks for it (g_spu_put_skip_hook).
 * The window rules and the armed-window state live here, apart from the item and the context, so a host test can run them.
 * The includer provides em_clock_ns(); EGADD is defined here when it is not defined yet. */
#ifndef EDGE223_ELIDE_H
#define EDGE223_ELIDE_H

#include <stdint.h>
#include <stdio.h>
#include "spu_jobrec.h"
#include "spu_host_put.h"

#ifndef EGADD
#define EGADD(x, n) __atomic_fetch_add(&(x), (n), __ATOMIC_RELAXED)
#endif

enum { EG_ELIDE_OFF, EG_ELIDE_ON, EG_ELIDE_CHECK, EG_ELIDE_MODES };
enum { EG_STAMP_BYTES = 16, EG_QUAD_BYTES = 16, EG_ELIDE_MIN_BYTES = 64, EG_ELIDE_CLOCK_POLL = 64 };
enum { EG_KEPT_NOT_PUBLISHED, EG_KEPT_RECORDING, EG_KEPT_TEST_OUTSIDE_REPLAY, EG_KEPT_NO_DEAD_RANGE, EG_KEPT_NOT_COPIED, EG_KEPT_N };
enum { EG_NOT_REFUSED = EG_KEPT_N };
static const unsigned long long k_eg_elide_report_ns = 10ull * 1000000000ull;
static int g_eg_elide;
static unsigned long long g_eg_elide_due_ns;
static unsigned long long g_ege_vertex_puts, g_ege_vertex_put_bytes, g_ege_armed, g_ege_elided, g_ege_elided_bytes, g_ege_would_elide,
    g_ege_would_elide_bytes, g_ege_kept[EG_KEPT_N];
static _Thread_local struct { const void* source; uint32_t ea, size, from, to; int armed; } t_ege_window;
static _Thread_local unsigned t_ege_polls;
static const char* const k_ege_kept_name[EG_KEPT_N] = { "not published", "recording", "test outside replay", "no dead range", "never copied" };

/* a vertex PUT of an item: LS [lo, hi) to EA ea, the item's vertexes at [item_start, item_start + item_need); published: its stamp is in
 * guest memory by this PUT or an earlier one; test_mode: PS3RECOMP_EDGE_GPUSKIN_TEST, where the LS holds the model's bytes and no stamp
 * reaches guest memory (only a job replay may leave those out, nothing reads guest memory there) */
typedef struct {
    const uint8_t* ls;
    uint32_t item_start, item_need, lo, hi, ea;
    int published, test_mode, jobrec_mode;
} eg_elide_put;

static void eg_elide_report(void)
{
    fprintf(stderr, "[edge-elide] mode %d: vertex PUTs %llu (%llu bytes), armed %llu; elided %llu (%llu bytes not copied); "
                    "would elide %llu (%llu bytes); kept whole:",
            g_eg_elide, g_ege_vertex_puts, g_ege_vertex_put_bytes, g_ege_armed, g_ege_elided, g_ege_elided_bytes, g_ege_would_elide,
            g_ege_would_elide_bytes);
    for (int i = 0; i < EG_KEPT_N; i++) fprintf(stderr, " %s %llu;", k_ege_kept_name[i], g_ege_kept[i]);
    fprintf(stderr, "\n");
}
static void eg_elide_report_if_due(void)
{
    const unsigned long long now = em_clock_ns();
    unsigned long long due = __atomic_load_n(&g_eg_elide_due_ns, __ATOMIC_RELAXED);
    if (now < due) return;
    if (!__atomic_compare_exchange_n(&g_eg_elide_due_ns, &due, now + k_eg_elide_report_ns, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    if (due) eg_elide_report();
}
static void eg_elide_drop_stale_window(void)
{
    if (!t_ege_window.armed) return;
    t_ege_window.armed = 0;
    EGADD(g_ege_kept[EG_KEPT_NOT_COPIED], 1);
}
/* the copy of the PUT eg_put armed (same source, EA and size): what it may leave out; check mode counts and leaves nothing out */
static int eg_put_skip(const void* source, uint32_t ea, uint32_t size, spu_put_skip* skip)
{
    if (!t_ege_window.armed || t_ege_window.source != source || t_ege_window.ea != ea || t_ege_window.size != size) return 0;
    t_ege_window.armed = 0;
    const unsigned long long dead_bytes = t_ege_window.to - t_ege_window.from;
    if (g_eg_elide == EG_ELIDE_CHECK) {
        EGADD(g_ege_would_elide, 1);
        EGADD(g_ege_would_elide_bytes, dead_bytes);
        return 0;
    }
    EGADD(g_ege_elided, 1);
    EGADD(g_ege_elided_bytes, dead_bytes);
    skip->skip_from = t_ege_window.from;
    skip->skip_to = t_ege_window.to;
    return 1;
}
/* why the PUT keeps all its bytes (an EG_KEPT_ reason), or EG_NOT_REFUSED with the dead range [*from, *to) in LS addresses: from the first
 * quad boundary at or after the stamp's end (and at or after the PUT's start) to the last quad boundary at or before the vertexes' end
 * (and the PUT's end); a range under EG_ELIDE_MIN_BYTES is not worth the window */
static int eg_elide_refusal(const eg_elide_put* put, uint32_t* from, uint32_t* to)
{
    if (!put->published) return EG_KEPT_NOT_PUBLISHED;
    if (put->jobrec_mode & SPU_JOBREC_RECORD) return EG_KEPT_RECORDING;
    if (put->test_mode && !(put->jobrec_mode & SPU_JOBREC_REPLAY)) return EG_KEPT_TEST_OUTSIDE_REPLAY;
    const uint32_t after_stamp = put->item_start + EG_STAMP_BYTES, vertexes_end = put->item_start + put->item_need;
    const uint32_t dead_from = ((put->lo > after_stamp ? put->lo : after_stamp) + EG_QUAD_BYTES - 1) & ~(EG_QUAD_BYTES - 1);
    const uint32_t dead_to = (put->hi < vertexes_end ? put->hi : vertexes_end) & ~(EG_QUAD_BYTES - 1);
    if (dead_to <= dead_from || dead_to - dead_from < EG_ELIDE_MIN_BYTES) return EG_KEPT_NO_DEAD_RANGE;
    *from = dead_from;
    *to = dead_to;
    return EG_NOT_REFUSED;
}
static void eg_elide_arm(const eg_elide_put* put)
{
    EGADD(g_ege_vertex_puts, 1);
    EGADD(g_ege_vertex_put_bytes, put->hi - put->lo);
    if (!(++t_ege_polls & (EG_ELIDE_CLOCK_POLL - 1))) eg_elide_report_if_due();
    uint32_t from = 0, to = 0;
    const int refusal = eg_elide_refusal(put, &from, &to);
    if (refusal != EG_NOT_REFUSED) { EGADD(g_ege_kept[refusal], 1); return; }
    t_ege_window.source = put->ls + put->lo;
    t_ege_window.ea = put->ea;
    t_ege_window.size = put->hi - put->lo;
    t_ege_window.from = from - put->lo;
    t_ege_window.to = to - put->lo;
    t_ege_window.armed = 1;
    EGADD(g_ege_armed, 1);
}

#endif
