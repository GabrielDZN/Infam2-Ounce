"""Clock-controlled WWS wall attribution with actual trace and release helpers."""
import os
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[2] / "engine/libs/spurs"
unit = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#define WWS_TRACE241_TEST 1
typedef struct { uint64_t thread_id; } ppu_context;
typedef struct { unsigned seq,k; uint64_t stamp241; } slot_state;
typedef struct { int module; slot_state s[2]; } mgr_state;
static uint64_t clock_ns;
static unsigned frame;
static volatile uint64_t s_prev_refused, s_prev_would, s_prev_taken, s_prev_left;
#define LD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
static uint64_t wws_ns(void) { return clock_ns; }
#include "wws_trace241.inc"
__thread ppu_context *g_active_ctx;
unsigned hz_trace241_frame(void) { return frame; }

static void *present(void *unused) {
    wws_trace241_finish(frame);
    return NULL;
}
static void *peer_job(void *arg) {
    w241_source(223);
    w241_publish(arg,24);
    return NULL;
}
static void boundary(unsigned us) {
    clock_ns = (uint64_t)us * 1000;
    pthread_t tid;
    assert(!pthread_create(&tid,NULL,present,NULL));
    assert(!pthread_join(tid,NULL));
    ++frame;
}
int main(void) {
    ppu_context main_thread={1}, other={2};
    mgr_state m={.module=218,.s={{.seq=3}}};
    g_active_ctx=&main_thread;
    for (unsigned i=0;i<3;i++) {
        w241_configure(i==0?NULL:i==1?"0":"11");
        assert(!w241_begin(&m,W241_TOKEN,0,3));
    }
    w241_configure("1");
    assert(!w241_begin(&m,W241_TOKEN,0,3)); /* before frame 1 */
    frame=1;
    g_active_ctx=&other;
    assert(!w241_begin(&m,W241_TOKEN,0,3));
    g_active_ctx=&main_thread;
    clock_ns=1000;
    assert(w241_begin(&m,W241_TOKEN,0,3));
    assert(!w241_begin(&m,W241_POLL,0,3));
    clock_ns=11000;
    w241_phase(W241_HELP,220);
    s_prev_refused=5; s_prev_would=4; s_prev_taken=3; s_prev_left=2;
    boundary(31);
    clock_ns=41000;
    w241_phase(W241_CTRL,0);
    s_prev_refused+=3; s_prev_would+=2; s_prev_taken+=1;
    clock_ns=44000;
    w241_phase(W241_SLEEP,0);
    clock_ns=49000;
    w241_phase(W241_CTRL,0);
    w241_source(218);
    w241_publish(&m.s[0],10);
    clock_ns=51000;
    w241_end(1,1,9);
    assert(w241_begin(&m,W241_POLL,0,3));
    clock_ns=56000;
    w241_end(1,0,21);
    assert(w241_begin(&m,W241_ARRAY,0,3));
    m.s[0].k=10;
    w241_publish(&m.s[0],11);
    clock_ns=59000;
    w241_end(1,1,11);
    assert(w241_begin(&m,W241_TOKEN,0,3));
    m.s[0].seq=4;
    w241_publish(&m.s[0],13); /* wrong generation */
    clock_ns=60000;
    w241_end(1,1,12);
    assert(w241_begin(&m,W241_TOKEN,0,4));
    m.s[0].k=13;
    w241_publish(&m.s[0],15); /* later publication cannot prove who released 12 */
    clock_ns=62000;
    w241_end(1,1,12);
    boundary(70);
    assert(w241_begin(&m,W241_FLUSH,0,0));
    clock_ns=76000;
    w241_end(1,1,0);
    boundary(80);
    assert(w241_begin(&m,W241_TOKEN,0,4));
    for(unsigned i=0;i<20;i++) boundary(100+20*i);
    w241_end(1,1,17);
    boundary(520);
    assert(w241_begin(&m,W241_FLUSH,0,0));
    w241_end(1,1,0);
    assert(w241_begin(&m,W241_TOKEN,0,4));
    pthread_t tid;
    assert(!pthread_create(&tid,NULL,peer_job,&m.s[0]));
    assert(!pthread_join(tid,NULL));
    clock_ns=532000;
    w241_end(1,1,23);
    boundary(535);
    assert(w241_begin(&m,W241_TOKEN,0,4));
    /* Presenter can complete its callback after the PPU sampled its clock
     * but before it loads the boundary ring. */
    boundary(545);
    clock_ns=544000;
    w241_phase(W241_SLEEP,0);
    clock_ns=551000;
    w241_end(1,1,27);
    boundary(555);
    frame=0; /* end of bounded tracing */
    assert(!w241_begin(&m,W241_TOKEN,0,4));
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'trace'
    subprocess.run([os.environ.get('CC','cc'), '-std=gnu17', '-O2', '-pthread', '-Wall',
                    '-Werror', '-I'+str(src), '-x','c','-', '-o',exe], input=unit, text=True, check=True)
    lines = subprocess.run([exe], capture_output=True, text=True, check=True).stderr.splitlines()
rows = [dict(x.split('=',1) for x in line.split()[1:]) for line in lines]
assert [r['f'] for r in rows[:3]] == ['1','2','3'], rows
assert [r['prev'] for r in rows[:3]] == ['5/4/3/2','3/2/1/0','0/0/0/0'], rows
assert rows[0]['us']=='30' and rows[0]['help']=='20' and rows[0]['m220']=='0/20'
assert rows[1]['us']=='31' and rows[1]['help']=='10' and rows[1]['sleep']=='5'
assert rows[1]['ctrl']=='16' and rows[1]['rel']=='1/0/1/2/1'
assert rows[1]['m218']=='21/0' and rows[1]['m220']=='0/10'
assert rows[2]['wait']=='0/0/0/6' and rows[2]['help']=='0'
assert any(int(row['lost']) for row in rows), rows
assert len(rows) <= 8, rows
assert rows[-2]["us"]=="10" and rows[-2]["lost"]=="0" and rows[-1]["us"]=="6", rows
assert rows[-3]['max']=='12/0/218/23/2/223/0', rows
print("PASS WWS wall time, release, split, disabled, owner, stale and overflow checks")
