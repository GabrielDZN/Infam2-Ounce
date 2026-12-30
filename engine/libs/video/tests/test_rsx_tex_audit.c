#include <stdio.h>
#include <string.h>

#include "../rsx_tex_audit.h"

static int failures;

#define CHECK(condition) do { if (!(condition)) { printf("failed line %d: %s\n", __LINE__, #condition); failures++; } } while (0)

enum { LOCAL = 0, MAIN = 1, TEXTURES = 640, PERIOD = 64 };

static uint32_t first_due(uint32_t now, uint32_t audit_frame, uint32_t period)
{
    uint32_t frame = now + 1u;
    while (frame - audit_frame < period) frame++;
    return frame;
}

static void check_parse(void)
{
    CHECK(rsx_tex_audit_parse(NULL) == 0);
    CHECK(rsx_tex_audit_parse("") == 0);
    CHECK(rsx_tex_audit_parse("0") == 0);
    CHECK(rsx_tex_audit_parse("-4") == 0);
    CHECK(rsx_tex_audit_parse("64x") == 0);
    CHECK(rsx_tex_audit_parse("3601") == 0);
    CHECK(rsx_tex_audit_parse("64") == 64);
    CHECK(rsx_tex_audit_parse("3600") == 3600);
}

static void check_period(void)
{
    const rsx_tex_audit_periods unset = {8, 0, 0};
    const rsx_tex_audit_periods large = {8, 0, PERIOD};
    const rsx_tex_audit_periods both = {8, 2, PERIOD};
    CHECK(rsx_tex_audit_period(&unset, LOCAL, 16385) == 8);
    CHECK(rsx_tex_audit_period(&unset, LOCAL, 1u << 24) == 8);
    CHECK(rsx_tex_audit_period(&large, LOCAL, 16384) == 8);
    CHECK(rsx_tex_audit_period(&large, LOCAL, 16385) == PERIOD);
    CHECK(rsx_tex_audit_period(&large, MAIN, 1u << 24) == 8);
    CHECK(rsx_tex_audit_period(&both, MAIN, 1u << 24) == 2);
    CHECK(rsx_tex_audit_period(&both, LOCAL, 64) == 8);
}

/* TEXTURES textures, `per_frame` of them made on each frame from `start`; no frame may get more than its share. */
static void check_spread(uint32_t start, uint32_t per_frame)
{
    static uint32_t due[TEXTURES];
    uint32_t worst = 0;
    for (uint32_t slot = 0; slot < TEXTURES; ++slot) {
        const uint32_t now = start + slot / per_frame;
        const uint32_t audit_frame = rsx_tex_audit_first(now, slot, PERIOD);
        due[slot] = first_due(now, audit_frame, PERIOD);
        CHECK(due[slot] - now >= 1 && due[slot] - now <= PERIOD);
    }
    for (uint32_t i = 0; i < TEXTURES; ++i) {
        uint32_t same = 0;
        for (uint32_t j = 0; j < TEXTURES; ++j) same += due[i] % PERIOD == due[j] % PERIOD;
        if (same > worst) worst = same;
    }
    CHECK(worst == TEXTURES / PERIOD);
}

int main(void)
{
    check_parse();
    check_period();
    check_spread(1000, TEXTURES);   /* a camera cut */
    check_spread(1000, 1);          /* one streamed in per frame */
    check_spread(0, 7);             /* slots ahead of the frame count */
    if (!failures) printf("tex audit: all checks passed\n");
    return failures ? 1 : 0;
}
