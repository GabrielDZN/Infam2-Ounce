/* Main-thread-only inclusive timers for the long 16B674 update. Each
 * id is the index of a complete call site in ppu_scene_probe.py. The
 * call includes its original trampoline drain where present. */
enum { SCENE283_ROOT=0, SCENE283_BRANCH=3, SCENE283_DETAIL=6,
       SCENE286_FIRST_CHILD=8, SCENE286_BUILD=18, SCENE286_BIND=21,
       SCENE286_PARENT=30, SCENE286_CLEANUP=31, SCENE286_BUILD_FIRST=32,
       SCENE286_BIND_FIRST=35, SCENE283_SITES=38,
       SCENE283_SITE_PC=0x16b674, SCENE283_REPORT_US=100000 };
typedef struct {
    uint64_t start, total, peak;
    unsigned count, child, bound_parent;
} scene283_timer;
static struct {
    scene283_timer timers[SCENE283_SITES];
    uint64_t last;
    unsigned lost, unbound;
} scene283;
static int scene283_enabled;

/* Only these direct children partition a parent. The other measurements
 * remain inclusive, including factory and constructor time. */
static scene283_timer* scene286_parent(unsigned id)
{
    if (id>=SCENE286_BIND_FIRST) return scene283.timers+SCENE286_BIND;
    if (id>=SCENE286_BUILD_FIRST) return scene283.timers+SCENE286_BUILD;
    if (id==SCENE286_CLEANUP || (id>=SCENE286_FIRST_CHILD && id<SCENE286_PARENT))
        return scene283.timers+SCENE286_PARENT;
    return NULL;
}

/* Configure after the main tracer, before any game thread starts. */
void hz_scene283_configure(const char* setting)
{
    scene283_enabled=trace241_enabled && setting && !strcmp(setting,"1");
}

uint64_t hz_scene283_begin(unsigned thread,unsigned id)
{
    if (thread!=1 || !scene283_enabled || id>=SCENE283_SITES) return 0;
    if (id>=SCENE283_DETAIL && !scene283.timers[SCENE283_BRANCH].start) return 0;
    scene283_timer* timer=scene283.timers+id;
    if (timer->start) return 0;  /* Count only the outer visit on re-entry. */
    if (id==SCENE283_ROOT) {
        if (!trace241_main.first || trace241_main.site!=SCENE283_SITE_PC || !hz_trace241_frame()) return 0;
    } else if (!scene283.timers[SCENE283_ROOT].start) return 0;
    scene283_timer* parent=scene286_parent(id);
    if (parent && !parent->start) {
        /* Legacy timers are inclusive even when entered by another caller.
         * Their totals then cannot partition the designated parent's time. */
        if (id>=SCENE286_CLEANUP) return 0;
        if (scene283.unbound<UINT32_MAX) scene283.unbound++;
        parent=NULL;
    }
    if (parent && parent->child) {
        scene283.lost++;
        return 0;
    }
    const uint64_t start=hz_input_now_ns();
    if (!start || start<trace241_main.last || start<scene283.last) {
        scene283.lost++;
        return 0;
    }
    if (parent) parent->child=id;
    timer->bound_parent=parent ? (unsigned)(parent-scene283.timers) : 0;
    scene283.last=start;
    timer->start=start;
    return start;
}

/* The generated scope passes a nonzero token only on thread 1. */
void hz_scene283_end(unsigned id,uint64_t token)
{
    if (!token || id>=SCENE283_SITES) return;
    scene283_timer* timer=scene283.timers+id;
    if (timer->start!=token) {
        scene283.lost++;
        return;
    }
    const uint64_t now=hz_input_now_ns();
    timer->start=0;
    scene283_timer* parent=timer->bound_parent ? scene283.timers+timer->bound_parent : NULL;
    timer->bound_parent=0;
    if (timer->child || (parent && (!parent->start || parent->child!=id)) ||
        now<scene283.last || now<token || timer->count==UINT32_MAX || now-token>UINT64_MAX-timer->total ||
        (id>=SCENE283_DETAIL && !scene283.timers[SCENE283_BRANCH].start)) {
        scene283.lost++;
        return;
    }
    if (parent) parent->child=0;
    scene283.last=now;
    const uint64_t elapsed=now-token;
    timer->total+=elapsed;
    timer->count++;
    if (elapsed>timer->peak) timer->peak=elapsed;
}

static void hz_scene283_report(const trace241_period* p,unsigned frame)
{
    if (!scene283_enabled) return;
    const scene283_timer* timers=scene283.timers;
    const scene283_timer* root=timers+SCENE283_ROOT;
    if (!root->count && !root->start && !scene283.lost) return;
    unsigned lost=scene283.lost;
    const scene283_timer* branch=timers+SCENE283_BRANCH;
    for (unsigned i=0;i<SCENE283_SITES;i++) {
        const scene283_timer* parent=i<SCENE283_DETAIL ? root : branch;
        lost+=timers[i].start!=0 || timers[i].total>parent->total || timers[i].peak>parent->peak;
    }
    /* A long span may be work after the call. Keep short calls in that case. */
    int report=lost || timers[SCENE283_BRANCH].count || root->peak>=SCENE283_REPORT_US*1000ull;
    for (unsigned i=0;!report && i<p->count;i++)
        report=p->spans[i].site==SCENE283_SITE_PC && p->spans[i].duration>=SCENE283_REPORT_US;
    if (report) {
#define SCENE283_TIMES(i) timers[i].count, (unsigned long long)(timers[i].total/1000u), \
                          (unsigned long long)(timers[i].peak/1000u)
        fprintf(stderr,"[scene283] f=%u end=%u start_ns=%llu lost=%u root=%u/%llu/%llu callback=%u/%llu/%llu "
                "update=%u/%llu/%llu branch=%u/%llu/%llu factory=%u/%llu/%llu ctor=%u/%llu/%llu\n",
                p->first,frame,(unsigned long long)p->epoch,lost,SCENE283_TIMES(0),SCENE283_TIMES(1),
                SCENE283_TIMES(2),SCENE283_TIMES(3),SCENE283_TIMES(4),SCENE283_TIMES(5));
        /* Print complete detail only for slow updates. A missing row is
         * detectable even if a routine was never called in this branch. */
        if (!lost && branch->count && root->peak>=SCENE283_REPORT_US*1000ull) {
            for (unsigned i=SCENE283_DETAIL;i<SCENE286_CLEANUP;i++)
                fprintf(stderr,"[scene285] f=%u end=%u start_ns=%llu site=%u calls=%u/%llu/%llu\n",
                        p->first,frame,(unsigned long long)p->epoch,i,SCENE283_TIMES(i));
            for (unsigned i=SCENE286_CLEANUP;i<SCENE283_SITES;i++)
                fprintf(stderr,"[scene286] f=%u end=%u start_ns=%llu site=%u calls=%u/%llu/%llu unbound=%u\n",
                        p->first,frame,(unsigned long long)p->epoch,i,SCENE283_TIMES(i),scene283.unbound);
        }
#undef SCENE283_TIMES
    }
    memset(&scene283,0,sizeof scene283);
}
