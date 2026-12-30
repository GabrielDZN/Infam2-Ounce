/* PS3_FD_STREAM's decision table (rsx_fd_stream.h): the one taken case, then each
 * input alone changed to its refusing value.
 *   gcc -std=c11 -I.. test_rsx_fd_stream.c && ./a.out */
#include "rsx_fd_stream.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void expect(const char* what, rsx_fds_input in, int want)
{
    const int got = rsx_fds_decide(&in);
    if (got == want) return;
    failures++;
    printf("[FAIL] %s: %s, expected %s\n", what, rsx_fds_reason_name(got), rsx_fds_reason_name(want));
}

int main(void)
{
    const rsx_fds_input taken = { .mode = 1, .fast_on = 1, .indexed = 1, .ranged_constants = 1 };
    expect("a streamed indexed draw, mode 1", taken, RSX_FDS_TAKE);
    rsx_fds_input in = taken;
    in.mode = 2;
    expect("mode 2", in, RSX_FDS_TAKE);

#define REFUSE(field, value, reason) do { rsx_fds_input c = taken; c.field = (value); expect(#field, c, reason); } while (0)
    REFUSE(mode, 0, RSX_FDS_OFF);
    REFUSE(fast_on, 0, RSX_FDS_OFF);
    REFUSE(diagnostics, 1, RSX_FDS_DIAG);
    REFUSE(wide, 1, RSX_FDS_WIDE);
    REFUSE(fastdraw_verify, 1, RSX_FDS_VERIFY);
    REFUSE(replay, 1, RSX_FDS_REPLAY);
    REFUSE(paused, 1, RSX_FDS_PAUSE);
    REFUSE(indexed, 0, RSX_FDS_NOT_INDEXED);
    REFUSE(resident_vertices, 1, RSX_FDS_RESIDENT_VERTICES);
    REFUSE(ranged_constants, 0, RSX_FDS_NO_RANGE);
    REFUSE(hud_split, 1, RSX_FDS_HUD);
    REFUSE(skip_fp, 1, RSX_FDS_SKIP_FP);
    REFUSE(icache_mismatch, 1, RSX_FDS_ICACHE);
#undef REFUSE

    for (int reason = 0; reason < RSX_FDS_N; reason++)
        if (!strcmp(rsx_fds_reason_name(reason), "?")) { failures++; printf("[FAIL] reason %d has no name\n", reason); }
    if (strcmp(rsx_fds_reason_name(RSX_FDS_N), "?")) { failures++; printf("[FAIL] out-of-range reason has a name\n"); }

    printf(failures ? "%d failure(s)\n" : "rsx_fd_stream: all checks passed\n", failures);
    return failures != 0;
}
