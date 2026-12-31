/* natives/main/switch/people_clock.cpp on a made-up memory: rates by distance, taking turns, busy, own time and back.
 * g++ -std=gnu++20 -O1 -w -D__SWITCH__ -mavx2 -mfma -include immintrin.h -I<dir with ppu_recomp.h> -Iengine/include -Iengine/runtime/ppu -Iengine/runtime
 *   -Iengine/runtime/memory -Iengine/runtime/platform -Iengine/libs/game -Inatives/main this natives/main/switch/people_clock.cpp */
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <assert.h>
#include "game_memory.h"
#include "switch/people_clock.h"
extern "C" { uint8_t* vm_base; int hz_far_people = 1; }
extern "C" void ppu_lean_st32(uint32_t ea, uint32_t v){ v=__builtin_bswap32(v); memcpy(vm_base+ea,&v,4); }
extern "C" { unsigned char g_ppu_st_pmap[1u<<20]; void ppu_store_pm_recheck(uint32_t,uint32_t){} void ppu_lean_st8(uint32_t,uint8_t){} void ppu_lean_st16(uint32_t,uint16_t){} void ppu_lean_st64(uint32_t,uint64_t){} }
using namespace game;
static const uint32_t C=0x00A2C500, COLE=0x01000000;
static void frame(float len){ static uint32_t tb; ppu_lean_st32(C+0xE4,++tb); storeFloat(C,len); storeFloat(C+0x10,1); storeFloat(C+8,len); storeFloat(C+0x18,len); storeFloat(C+0x28,len*0.5f); }
int main(){
    vm_base=(uint8_t*)calloc(1,0x02000000); ppu_lean_st32(0x00A6E9E4,COLE);
    for(int lvl=1;lvl<=2;lvl++) for(float fps: {60.f,45.f,30.f}) { hz_far_people=lvl;
        printf("nivel %d %2.0f fps:",lvl,fps);
        for(float m: {5.f,20.f,40.f,70.f,150.f}) {
            const int N=64; int n[N]={0},maxAtOnce=0; const int F=600;
            for(int f=0;f<F;f++){ frame(1/fps); int now=0;
                for(int i=0;i<N;i++){ uint32_t e=0x01100000+i*0x2100; storeFloat(e+0xE0,m*100); now+=people_due(e,0)?(n[i]++,1):0; }
                if(now>maxAtOnce)maxAtOnce=now; }
            int lo=1<<30,hi=0; for(int i=0;i<N;i++){ if(n[i]<lo)lo=n[i]; if(n[i]>hi)hi=n[i]; }
            printf("  %3.0fm %4.1f/s (max %d de 64)",m,hi*fps/F,maxAtOnce); assert(hi-lo<=1);
        } puts(""); }
    /* busy: every frame for that long, then back */
    hz_far_people=1; uint32_t e=0x01500000; storeFloat(e+0xE0,20000); int n=0; people_busy(e,1.0f);
    for(int f=0;f<60;f++){ frame(1/60.f); n+=people_due(e,0); } assert(n>=59); n=0;
    for(int f=0;f<60;f++){ frame(1/60.f); n+=people_due(e,0); } assert(n<=9);
    /* own time and back */
    frame(1/60.f); float a=loadFloat(C+8),b=loadFloat(C+0x18),c=loadFloat(C+0x28);
    people_enter(0.1f); assert(fabsf(loadFloat(C+8)-0.1f)<1e-7 && fabsf(loadFloat(C+0x28)-0.05f)<1e-6 && loadFloat(C)==1/60.f); people_enter(0.2f);
    people_leave(); assert(loadFloat(C+8)==a&&loadFloat(C+0x18)==b&&loadFloat(C+0x28)==c); people_leave();
    /* paused clock, no Cole, bad place */
    frame(0); people_enter(0.1f); people_leave(); assert(loadFloat(C+8)==0);
    frame(1/60.f); storeFloat(e+0xE0,NAN); assert(people_due(e,0)); ppu_lean_st32(0x00A6E9E4,0); frame(1/60.f); storeFloat(e+0xE0,20000); assert(people_due(e,0));
    puts("ok"); }
