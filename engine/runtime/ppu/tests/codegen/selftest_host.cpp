/* The self-test of the NEON forms, the forms with known facts included, on the host (shim/arm_neon.h). usage: selftest_host [rounds] */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "ppu_vmx.h"
#include "ppu_vmx_neon_selftest.h"

int main(int argc, char** argv)
{
    long lanes = 0;
    const long bad = ppu_vmx_neon_selftest(argc > 1 ? atol(argv[1]) : 20000, &lanes);
    printf("self-test: %ld differences, %ld lanes and vectors checked\n", bad, lanes);
    return bad != 0;
}
