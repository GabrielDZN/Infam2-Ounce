/* PPU1 owns its row. The presenting thread publishes only timestamps,
 * without touching WWS state or waiting on a worker. Durations are wall ns. */
enum w241_kind { W241_TOKEN, W241_ARRAY, W241_POLL, W241_FLUSH };
enum w241_part { W241_CTRL, W241_HELP, W241_SLEEP };
#if defined(__SWITCH__) || defined(WWS_TRACE241_TEST)
extern unsigned hz_trace241_frame(void) __attribute__((weak));
extern __thread ppu_context *g_active_ctx __attribute__((weak));
enum { W241_RING=8, W241_FIRST=200, W241_LAST=223, W241_OTHER=24 };
enum { W241_MAIN=1, W241_OTHER_THREAD, W241_CLAIM, W241_UNKNOWN, W241_PENDING };
static int w241_enabled;
static uint64_t w241_boundary[W241_RING];
static unsigned w241_completed;
static __thread unsigned w241_publisher;
static __thread int w241_active;

typedef struct {
    uint64_t phase[3], wall[4], mod[W241_OTHER+1][2], longest, longest_help;
    unsigned calls[4], releases[6], jobs, split, lost;
    unsigned kind, owner, target, source, module;
} w241_row;

typedef struct {
    w241_row row;
    mgr_state *manager;
    uint64_t start,last,help,before;
    unsigned frame,kind,part,slot,seq,helper;
} w241_state;
static w241_state w241; /* only the unique thread with guest ID 1 accesses this */

static void w241_configure(const char *flag)
{
    w241_enabled=hz_trace241_frame && flag && !strcmp(flag,"1");
}

/* Pack the frame ID and low microseconds together. Readers cannot observe
 * a time from the previous lap with the current ID. */
void wws_trace241_finish(unsigned frame)
{
    if (!frame) return;
    uint64_t stamp=((uint64_t)frame<<32)|(uint32_t)(wws_ns()/1000);
    __atomic_store_n(&w241_boundary[frame%W241_RING],stamp,__ATOMIC_RELEASE);
    __atomic_store_n(&w241_completed,frame,__ATOMIC_RELEASE);
}

/* run_one supplies the actual module. Only the first advancement after
 * job_done is job-owned. A later barrier/marker advancement is a claim. */
static inline void w241_source(unsigned module)
{
    if (w241_enabled)
        w241_publisher=((module&255u)<<8)|(w241_active?W241_MAIN:W241_OTHER_THREAD);
}
static inline void w241_publish(slot_state *s,unsigned k)
{
    if (!w241_enabled) return;
    unsigned source=w241_publisher?w241_publisher:W241_CLAIM;
    w241_publisher=0;
    if (k==s->k) return;
    uint64_t stamp=((uint64_t)source<<40)|((uint64_t)(s->seq&255)<<32)|((uint64_t)s->k<<16)|k;
    __atomic_store_n(&s->stamp241,stamp,__ATOMIC_RELEASE);
}

static unsigned w241_bucket(unsigned m)
{
    return m>=W241_FIRST && m<=W241_LAST ? m-W241_FIRST : W241_OTHER;
}

static void w241_emit(void)
{
    w241_row *r=&w241.row;
    uint64_t total=r->phase[0]+r->phase[1]+r->phase[2];
    if (!total && !r->lost && !r->longest) {
        memset(r,0,sizeof *r);
        return;
    }
    char mods[896];
    size_t pos=0;
    for (unsigned i=0;i<=W241_OTHER;i++) {
        if (!r->mod[i][0] && !r->mod[i][1]) continue;
        int n=snprintf(mods+pos,sizeof mods-pos," m%u=%llu/%llu",i==W241_OTHER?0:i+W241_FIRST,
            (unsigned long long)(r->mod[i][0]/1000),(unsigned long long)(r->mod[i][1]/1000));
        if (n<0 || (size_t)n>=sizeof mods-pos) break;
        pos+=(size_t)n;
    }
    mods[pos]=0;
    static uint64_t prev_seen[4];
    const uint64_t prev_now[4]={LD(s_prev_refused),LD(s_prev_would),LD(s_prev_taken),LD(s_prev_left)};
    unsigned long long prev[4];
    for (unsigned i=0;i<4;i++) { prev[i]=(unsigned long long)(prev_now[i]-prev_seen[i]); prev_seen[i]=prev_now[i]; }
#define W241_US(n) ((unsigned long long)((n)/1000))
    fprintf(stderr,"[wws241] f=%u us=%llu help=%llu sleep=%llu ctrl=%llu wait=%llu/%llu/%llu/%llu "
        "calls=%u/%u/%u/%u jobs=%u rel=%u/%u/%u/%u/%u max=%llu/%u/%u/%u/%u/%u/%llu split=%u lost=%u%s prev=%llu/%llu/%llu/%llu\n",
        w241.frame,W241_US(total),W241_US(r->phase[1]),W241_US(r->phase[2]),W241_US(r->phase[0]),
        W241_US(r->wall[0]),W241_US(r->wall[1]),W241_US(r->wall[2]),W241_US(r->wall[3]),
        r->calls[0],r->calls[1],r->calls[2],r->calls[3],r->jobs,r->releases[1],r->releases[2],
        r->releases[3],r->releases[4],r->releases[5],W241_US(r->longest),r->kind,r->owner,
        r->target,r->source,r->module,W241_US(r->longest_help),r->split,r->lost,mods,
        prev[0],prev[1],prev[2],prev[3]);
#undef W241_US
    memset(r,0,sizeof *r);
}

static void w241_add(uint64_t until)
{
    uint64_t dt=until-w241.last;
    int helping=w241.part==W241_HELP;
    unsigned module=helping?w241.helper:(unsigned)w241.manager->module;
    w241.row.phase[w241.part]+=dt;
    w241.row.wall[w241.kind]+=dt;
    w241.row.mod[w241_bucket(module)][helping]+=dt;
    if (helping) w241.help+=dt;
    w241.last=until;
}

static void w241_roll(uint64_t now)
{
    unsigned closed=__atomic_load_n(&w241_completed,__ATOMIC_ACQUIRE);
    if (!w241.frame || closed<w241.frame) return;
    if (!w241_active) {
        w241_emit();
        w241.frame=closed+1;
        return;
    }
    while (w241.frame<=closed) {
        uint64_t stamp=__atomic_load_n(&w241_boundary[w241.frame%W241_RING],__ATOMIC_ACQUIRE);
        uint64_t age=(uint32_t)(now/1000-(uint32_t)stamp);
        /* A boundary can arrive between sampling now and reading closed.
         * Leave that future cut for the next event in the outer call. */
        if ((unsigned)(stamp>>32)==w241.frame && age>UINT32_MAX/2) break;
        if ((unsigned)(stamp>>32)!=w241.frame || age>now/1000) {
            /* Missed boundaries cannot be charged to any one source frame. */
            ++w241.row.lost;
            w241_emit();
            w241.frame=closed+1;
            w241.last=now;
            break;
        }
        uint64_t cut=(now/1000-age)*1000;
        if (cut>w241.last) w241_add(cut);
        ++w241.row.split;
        w241_emit();
        ++w241.frame;
    }
}

static int w241_begin(mgr_state *m,unsigned kind,unsigned slot,unsigned seq)
{
    if (!w241_enabled || w241_active || !&g_active_ctx || !g_active_ctx || g_active_ctx->thread_id!=1) return 0;
    unsigned frame=hz_trace241_frame();
    w241_roll(0); /* inactive, only flush a completed row */
    if (!frame) return 0;
    if (!w241.frame) w241.frame=frame;
    w241.manager=m;
    w241.kind=kind;
    w241.slot=slot;
    w241.seq=seq;
    w241.before=__atomic_load_n(&m->s[slot].stamp241,__ATOMIC_ACQUIRE);
    w241.start=w241.last=wws_ns();
    w241.part=W241_CTRL;
    w241.help=0;
    ++w241.row.calls[kind];
    w241_active=1;
    return 1;
}

static inline void w241_phase(unsigned part,unsigned module)
{
    if (!w241_active) return;
    uint64_t now=wws_ns();
    w241_roll(now);
    w241_add(now);
    w241.part=part;
    w241.helper=module;
    if (part==W241_HELP) ++w241.row.jobs;
}

static void w241_end(int tracked,int done,unsigned target)
{
    if (!tracked) return;
    uint64_t stamp=__atomic_load_n(&w241.manager->s[w241.slot].stamp241,__ATOMIC_ACQUIRE);
    uint64_t now=wws_ns();
    w241_roll(now);
    w241_add(now);
    w241_active=0;
    if (w241.kind==W241_FLUSH) return;
    unsigned source=done?W241_UNKNOWN:W241_PENDING, module=0;
    if (done && w241.before!=stamp && ((stamp>>32)&255)==w241.seq &&
        ((stamp>>16)&65535)<target && target<=(stamp&65535)) {
        source=(unsigned)(stamp>>40)&255;
        module=(unsigned)(stamp>>48)&255;
    }
    w241_row *r=&w241.row;
    ++r->releases[source];
    /* Whole-call maximum belongs to the ending row. Only the sums split. */
    if (now-w241.start>r->longest) {
        r->longest=now-w241.start;
        r->longest_help=w241.help;
        r->kind=w241.kind;
        r->owner=(unsigned)w241.manager->module;
        r->target=target;
        r->source=source;
        r->module=module;
    }
}
#else
#define w241_enabled 0
#define w241_configure(x) ((void)0)
#define w241_publish(s,k) ((void)0)
#define w241_source(m) ((void)0)
#define w241_begin(m,kind,s,seq) 0
#define w241_phase(part,m) ((void)0)
#define w241_end(tracked,done,target) ((void)(tracked))
#endif
