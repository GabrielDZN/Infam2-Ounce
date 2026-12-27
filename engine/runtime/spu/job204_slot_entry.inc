/* Included once by the job 204 overlay. Check mode never changes a live
 * register. Even on a mismatch the caller runs its original loop. */
#include "job204_slot_div.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { J204_SLOT_OFF, J204_SLOT_FAST, J204_SLOT_COMPARE };

static __attribute__((cold,noinline)) int job204_slot_init(int* mode)
{
    const char* setting=getenv("PS3_NATIVE_J204_SLOT_DIV");
    const char* master=getenv("PS3_SPU_NATIVE");
    int selected=J204_SLOT_OFF;
    if (setting && !(master && master[0]=='0')) {
        if (!strcmp(setting,"1")) selected=J204_SLOT_FAST;
        if (!strcmp(setting,"2")) selected=J204_SLOT_COMPARE;
    }
    int expected=-1;
    if (!__atomic_compare_exchange_n(mode,&expected,selected,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED))
        return expected;
    if (selected) fprintf(stderr,"[j204-slot] %s\n",selected==J204_SLOT_COMPARE ? "checking" : "enabled");
    return selected;
}

static __attribute__((noinline,cold)) void job204_slot_check(
        int* mode, u128 value, u128 bit, u128 divisor, u128 quotient)
{
    u128 actual[7]={value,bit,divisor,quotient};
    if (!job204_slot_complete(actual,actual+1,actual+2,actual+3,actual+4,actual+5,actual+6)) return;
    u128 trial,borrow,difference;
    do {
        trial=spu_or(quotient,bit);
        bit=spu_rotqmbii(bit,-1);
        borrow=spu_clgt(divisor,value);
        difference=spu_sf(divisor,value);
        divisor=spu_rotqmbii(divisor,-1);
        quotient=spu_selb(trial,quotient,borrow);
        value=spu_selb(difference,value,borrow);
    } while (bit._u32[0]);
    const u128 expected[7]={value,bit,divisor,quotient,trial,borrow,difference};
    static unsigned long long checks;
    const unsigned long long n=__atomic_add_fetch(&checks,1,__ATOMIC_RELAXED);
    if (memcmp(expected,actual,sizeof expected)) {
        __atomic_store_n(mode,J204_SLOT_OFF,__ATOMIC_RELAXED);
        fprintf(stderr,"[j204-slot] checked=%llu differ=1 DIFFER disabled\n",n);
    } else if (!(n&(n-1u))) fprintf(stderr,"[j204-slot] checked=%llu differ=0\n",n);
}

static inline __attribute__((always_inline)) int job204_slot_try(
        u128* value, u128* bit, u128* divisor, u128* quotient,
        u128* trial, u128* borrow, u128* difference)
{
    static int mode=-1;
    int selected=__atomic_load_n(&mode,__ATOMIC_RELAXED);
    if (__builtin_expect(selected<0,0)) selected=job204_slot_init(&mode);
    if (selected==J204_SLOT_FAST)
        return job204_slot_complete(value,bit,divisor,quotient,trial,borrow,difference);
    if (__builtin_expect(selected==J204_SLOT_COMPARE,0))
        job204_slot_check(&mode,*value,*bit,*divisor,*quotient);
    return 0;
}
