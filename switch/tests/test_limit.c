/* cc -Wall -I ../horizon/include test_limit.c && ./a.out : the meter's bottleneck rule (hz_limit.h). */
#include "hz_limit.h"
#include <stdio.h>

static int bad;
static void check(const char *what, int got, int want)
{
    if (got != want) { ++bad; printf("FAILED: %s: %d, not %d\n", what, got, want); }
}
int main(void)
{
    /* measured on the console */
    check("MAIN 90 RSX 85 GPU 54", hz_limit_of(22, 30, 54, 90, 85, 0), HZ_LIMIT_CPU_MAIN);
    check("MAIN 82 RSX 95 GPU 60", hz_limit_of(21, 30, 60, 82, 95, 0), HZ_LIMIT_CPU_DRAW);
    check("MAIN 43 RSX 98 VKREC 40 GPU 34", hz_limit_of(15, 30, 34, 43, 98, 40), HZ_LIMIT_CPU_DRAW);
    check("MAIN 60 RSX 50 GPU 95", hz_limit_of(24, 30, 95, 60, 50, 0), HZ_LIMIT_GPU);
    check("at the 30 fps cap", hz_limit_of(29.9, 30, 70, 85, 80, 0), HZ_LIMIT_CAP);
    /* the edges */
    check("no cap", hz_limit_of(60, 0, 54, 90, 85, 0), HZ_LIMIT_CPU_MAIN);
    check("GPU near full wins over a full thread", hz_limit_of(24, 30, 88, 97, 90, 0), HZ_LIMIT_GPU);
    check("GPU unknown", hz_limit_of(24, 30, -1, 70, 81, 0), HZ_LIMIT_CPU_DRAW);
    check("the recorder", hz_limit_of(24, 30, 60, 84, 85, 93), HZ_LIMIT_CPU_RECORD);
    check("nothing is full", hz_limit_of(24, 30, 87, 79, 79, 0), HZ_LIMIT_NONE);
    /* a change shows after two updates; one odd second does not */
    hz_limit_hold h = {HZ_LIMIT_NONE, HZ_LIMIT_NONE};
    static const int in[] = {HZ_LIMIT_CPU_MAIN, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_GPU, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_GPU, HZ_LIMIT_GPU};
    static const int out[] = {HZ_LIMIT_NONE, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_CPU_MAIN, HZ_LIMIT_GPU};
    for (int i = 0; i < 6; ++i) check("steady", hz_limit_steady(&h, in[i]), out[i]);
    puts(bad ? "FAILED" : "ok");
    return bad != 0;
}
