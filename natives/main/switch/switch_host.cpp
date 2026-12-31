/* What natives/main asks of the PC engine and the Switch 2 engine does not have (yet): each answer is the one that makes the
 * caller do as the game does. The rows that would need more stay off (switch_rows.h). */
#include <stdio.h>
#include "../game_memory.h"
#include "ps3emu/pc_stats.h"
#include "ps3emu/pc_phys_host.h"
#include "ps3emu/pc_pose_host.h"
#include "../../../engine/libs/game/inf2_worldclock.h"
#include "../../../engine/libs/game/inf2_transforms.h"
#include "../../../engine/libs/game/inf2_tick.h"
#include "../../../engine/libs/game/pc_light_kicks.h"

extern "C" {
/* the careful store: the lift's own accessor, which knows the reserved lines and the watched table of contents */
void ppu_lean_st8(uint32_t ea, uint8_t v)   { const ppu_mm m = ppu_mm_take(); vm_write8_mm(&m, ea, v); }
void ppu_lean_st16(uint32_t ea, uint16_t v) { const ppu_mm m = ppu_mm_take(); vm_write16_mm(&m, ea, v); }
void ppu_lean_st32(uint32_t ea, uint32_t v) { const ppu_mm m = ppu_mm_take(); vm_write32_mm(&m, ea, v); }
void ppu_lean_st64(uint32_t ea, uint64_t v) { const ppu_mm m = ppu_mm_take(); vm_write64_mm(&m, ea, v); }

/* no page of counters, no live switches */
uint64_t* pc_stat_slot(const char*, const char*, const char*, int) { static uint64_t nobody; return &nobody; }
void pc_switch_add(const char*, const char*, const char*, int, pc_switch_fn) {}

/* no pool batches, no poses without a job, no recorder of render commands, no world clock: everything is due every frame */
const pc_phys_host* pc_phys_host_table(void) { return 0; }
const pc_pose_host* pc_pose_host_table(void) { return 0; }
int inf2_gfx_ops(uint32_t, const uint32_t*, uint32_t, uint32_t, uint32_t) { return 0; }
int inf2_tick_phase(struct ppu_context*, uint32_t, uint32_t, uint32_t) { return 0; }
void inf2_xf_install(inf2_xf_fn, inf2_xf_fn) {}
int pc_light_gather_wanted(uint32_t, uint32_t, uint32_t) { return 1; }
int wc_on(void) { return 0; }
int wc_tier(uint32_t) { return WC_EVERY_FRAME; }
int wc_due(uint32_t, float* dt) { if (dt) *dt = game::loadFloat(0x00A2C508u); return 1; }   /* the frame's length */
void wc_enter(float) {}
void wc_leave(void) {}
void wc_promote(uint32_t, float) {}
void wc_steady(uint32_t, float) {}
uint32_t wc_serial(uint32_t) { return 0; }
}
