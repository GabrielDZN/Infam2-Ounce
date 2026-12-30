/* Written before guest or display threads start. Timing belongs to main PPU 1,
 * independent of the frame-clock thread advancing the source frame number. */
enum { TRACE241_LAST = 12000, TRACE241_SLOTS = 48, TRACE241_MIN_US = 250 };
static int trace241_enabled;

void hz_trace241_configure(const char *setting)
{
    trace241_enabled = setting && !strcmp(setting, "1");
}

unsigned hz_trace241_frame(void)
{
    if (!trace241_enabled) return 0;
    const unsigned f = (unsigned)(hz_input_stamp() >> 32);
    return f <= TRACE241_LAST ? f : 0;
}

#ifndef TRACE241_TEST
extern void wws_trace241_finish(unsigned) __attribute__((weak));
#endif
static void hz_trace241_rollover(unsigned previous)
{
    if (!trace241_enabled || !previous || previous > TRACE241_LAST) return;
#ifndef TRACE241_TEST
    if (!wws_trace241_finish) return;
#endif
    wws_trace241_finish(previous);
}

typedef struct {
    uint64_t epoch, last, sleep_ns, peak_ns;
    unsigned first, site, count, lost, sleep_lr, sleeps;
    struct { unsigned site, offset, duration; } spans[TRACE241_SLOTS];
} trace241_period;

/* Only main PPU 1 enters these two hooks. No other thread reads this state. */
static trace241_period trace241_main;
#include "hz_scene283.inc"
void hz_trace241_sleep(unsigned lr, uint64_t elapsed_ns)
{
    trace241_period *p = &trace241_main;
    if (!p->first) return;
    p->sleeps++;
    p->sleep_ns += elapsed_ns;
    if (elapsed_ns > p->peak_ns) {
        p->peak_ns = elapsed_ns;
        p->sleep_lr = lr;
    }
}

/* The CTR recorded here is the guest's requested target. Keep the loader
 * override and trampoline in the measured interval. Nested callbacks belong
 * to their outer dispatcher. No worker or presentation thread reads this. */
enum { D244_SLOTS=128, D244_PROBES=8, D244_TOP=6 };
typedef struct {
    unsigned target, count;
    uint64_t ticks, peak;
} dispatch244_entry;
static struct {
    dispatch244_entry slots[D244_SLOTS];
    unsigned measuring, active, target, lr, count, lost;
    unsigned peak_target, peak_lr;
    uint64_t origin, site_offset, start, ticks, peak, peak_offset;
} dispatch244;

static inline uint64_t dispatch244_tick(void)
{
#ifdef TRACE241_TEST
    return hz_input_now_ns();
#else
    return armGetSystemTick();
#endif
}

static inline uint64_t dispatch244_ns(uint64_t ticks)
{
#ifdef TRACE241_TEST
    return ticks;
#else
    return armTicksToNs(ticks);
#endif
}

int hz_dispatch244_begin(unsigned thread, unsigned target, unsigned lr)
{
    if (thread!=1 || !dispatch244.measuring || dispatch244.active) return 0;
    dispatch244.active=1;
    dispatch244.target=target;
    dispatch244.lr=lr;
    dispatch244.start=dispatch244_tick();
    return 1;
}

void hz_dispatch244_end(void)
{
    uint64_t elapsed=dispatch244_tick()-dispatch244.start;
    if (!dispatch244.active) return;
    dispatch244.active=0;
    ++dispatch244.count;
    dispatch244.ticks+=elapsed;
    unsigned target=dispatch244.target;
    if (elapsed>dispatch244.peak || dispatch244.count==1) {
        dispatch244.peak=elapsed;
        dispatch244.peak_target=target;
        dispatch244.peak_lr=dispatch244.lr;
        dispatch244.peak_offset=dispatch244.site_offset+dispatch244_ns(dispatch244.start-dispatch244.origin);
    }
    /* Always retain the global peak and total, even on a full probe chain. */
    unsigned first=(target*UINT32_C(2654435761))>>25;
    for (unsigned j=0;j<D244_PROBES;j++) {
        dispatch244_entry *e=&dispatch244.slots[(first+j)%D244_SLOTS];
        if (e->count && e->target!=target) continue;
        e->target=target;
        ++e->count;
        e->ticks+=elapsed;
        if (elapsed>e->peak) e->peak=elapsed;
        return;
    }
    ++dispatch244.lost;
}

static void dispatch244_report(const trace241_period *p,unsigned frame)
{
    if (!dispatch244.count && !dispatch244.active) return;
    const dispatch244_entry *top[D244_TOP]={0};
    for (unsigned i=0;i<D244_SLOTS;i++) {
        const dispatch244_entry *e=&dispatch244.slots[i];
        if (!e->count) continue;
        for (unsigned j=0;j<D244_TOP;j++) {
            if (top[j] && top[j]->ticks>=e->ticks) continue;
            for (unsigned k=D244_TOP-1;k>j;k--) top[k]=top[k-1];
            top[j]=e;
            break;
        }
    }
    char list[448];
    size_t used=0;
    for (unsigned j=0;j<D244_TOP && top[j];j++) {
        const dispatch244_entry *e=top[j];
        int n=snprintf(list+used,sizeof list-used," %x/%u/%llu/%llu",e->target,e->count,
            (unsigned long long)(dispatch244_ns(e->ticks)/1000),
            (unsigned long long)(dispatch244_ns(e->peak)/1000));
        if (n<0 || (size_t)n>=sizeof list-used) break;
        used+=(size_t)n;
    }
    list[used]=0;
    fprintf(stderr,"[dispatch244] f=%u end=%u start_ns=%llu calls=%u us=%llu lost=%u peak=%x/%x/%llu/%llu top%s\n",
            p->first,frame,(unsigned long long)p->epoch,dispatch244.count,
            (unsigned long long)(dispatch244_ns(dispatch244.ticks)/1000),
            dispatch244.lost+dispatch244.active,dispatch244.peak_target,dispatch244.peak_lr,
            (unsigned long long)(dispatch244.peak_offset/1000),
            (unsigned long long)(dispatch244_ns(dispatch244.peak)/1000),list);
    memset(&dispatch244,0,sizeof dispatch244);
}

static void trace241_report(const trace241_period *p, unsigned frame, uint64_t now)
{
    char spans[1400];
    unsigned used = 0, lost = p->lost;
    for (unsigned i = 0; i < p->count; ++i) {
        int n = snprintf(spans+used, sizeof spans-used, " %x/%u/%u",
                         p->spans[i].site, p->spans[i].offset, p->spans[i].duration);
        if (n <= 0 || (size_t)n >= sizeof spans-used) { lost += p->count-i; break; }
        used += (unsigned)n;
    }
    spans[used] = 0;
    fprintf(stderr, "[main241] f=%u end=%u start_ns=%llu us=%llu sleep=%llu/%u/%x/%llu lost=%u spans%s\n",
            p->first, frame, (unsigned long long)p->epoch, (unsigned long long)((now-p->epoch)/1000),
            (unsigned long long)(p->sleep_ns/1000), p->sleeps, p->sleep_lr,
            (unsigned long long)(p->peak_ns/1000), lost, spans);
}

/* Boundaries precede each direct call in the lifted main loop. A span includes
 * the call, trampoline and following straight-line work up to the next mark.
 * Omitted short spans leave a hole, never charged to a neighbouring call. */
void hz_trace241_mark(unsigned thread, unsigned site)
{
    if (thread != 1) return;
    const unsigned frame = hz_trace241_frame();
    dispatch244.measuring=0;
    if (!frame) return;
    trace241_period *p = &trace241_main;
    uint64_t now = hz_input_now_ns();
    if (p->first && now >= p->last) {
        const uint64_t elapsed = (now - p->last) / 1000;
        const uint64_t offset = (p->last - p->epoch) / 1000;
        if (elapsed >= TRACE241_MIN_US) {
            if (p->count < TRACE241_SLOTS && elapsed <= UINT32_MAX && offset <= UINT32_MAX) {
                unsigned i = p->count++;
                p->spans[i].site = p->site;
                p->spans[i].offset = (unsigned)offset;
                p->spans[i].duration = (unsigned)elapsed;
            } else p->lost++;
        }
    }
    if (site == 0x002c0020u) {
        if (p->first) {
            trace241_report(p, frame, now);
            dispatch244_report(p, frame);
            hz_scene283_report(p,frame);
            now = hz_input_now_ns();
        }
        p->first = frame;
        p->epoch = now;
        p->sleep_ns = p->peak_ns = 0;
        p->sleep_lr = p->sleeps = p->count = p->lost = 0;
    }
    p->last = now;
    p->site = site;
    if (site==0x0007A1ACu && p->first) {
        dispatch244.measuring=1;
        dispatch244.origin=dispatch244_tick();
        dispatch244.site_offset=now-p->epoch;
    }
}
