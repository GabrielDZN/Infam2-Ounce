/* (rnd1) Stubs for test_rsx_draw_delta's Windows link: the runtime pieces the
 * draw engine names but the test does not exercise. */
#include <stdint.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif
void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end);
void gcm_split_run(uint32_t kind, uint32_t a, uint32_t b, uint32_t c) { (void)kind; (void)a; (void)b; (void)c; }
void ps3_host_place_self_once(int role) { (void)role; }
int ps3_limits_format(char* buf, int len, int size) { (void)buf; (void)size; return len; }
int ps3_limits_take_frame(char* buf, int len, int size) { (void)buf; (void)size; return len; }
int ps3_limits_pending(void) { return 0; }
unsigned long long ps3_ms_now(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000u + (unsigned long long)t.tv_nsec / 1000000u;
#endif
}

/* The Switch build's draw engine also names the console's input and trace probes: all off here. Only linked with
 * -D__SWITCH__ (vk_threaded_host.sh, variants sw and tsansw). */
#ifdef __SWITCH__
#include "hz_input_probe.h"
#include "hz_pose_link.h"
#include "hz_jump_flow.h"
#include "rsx_trace241.h"
int hz_link_enabled, hz_flow_enabled;
int hz_link_draw(uint64_t seq, unsigned draw) { (void)seq; (void)draw; return 0; }
int hz_flow_watching(void) { return 0; }
void hz_flow_render(void) {}
unsigned hz_pause_epoch(void) { return 0; }
uint64_t hz_input_stamp(void) { return 0; }
_Thread_local rsx241_state rsx241;
#endif
