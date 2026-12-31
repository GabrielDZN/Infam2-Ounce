/* Which rows of main_thread.cpp's table run on the console. HZ_MAIN (the start menu, "Funcoes refeitas"): 0 or unset none,
 * 1 the ones that work alone on the main thread's own data, 2 also physics, poses and the submission of draws. A group's own
 * switch (PS3_PC_...=0|1) wins over the level.
 *
 * Off at every level, whatever the switches say:
 *  - what hands work to other threads with plain stores (job pushes, rings, heap locks, audio queue, effect kicks): right on
 *    x86, where stores are seen in order; on ARM each needs a look at its barriers first;
 *  - what needs the PC engine's world clock, batches or render recorder;
 *  - functions the Switch engine has a hook of its own on (Install asks ppu_hook_get). */
#pragma once
#include <stdint.h>
namespace game {
static constexpr int8_t kNever = 99;
struct SwitchLevel { uint8_t group; int8_t level; };
static constexpr SwitchLevel kSwitchLevels[] = {
    {0, 1}, {2, 1}, {3, 1}, {4, 1}, {9, 1}, {11, 1}, {12, 1}, {14, 1}, {16, 1}, {19, 1}, {90, 1}, {92, 1}, {112, 1},
    {1, 2}, {6, 2}, {7, 2}, {8, 2}, {13, 2}, {18, 2}, {61, 2}, {84, 2}, {110, 2}, {111, 2}, {113, 2},
};
static constexpr int switchLevel(int group)
{
    for (const SwitchLevel& l : kSwitchLevels) if (l.group == group) return l.level;
    return kNever;
}
/* rows of a group that is on, left to the game: the pass's job pushes, the copies and the fill (the engine's own notes on writes) */
static constexpr bool switchLeft(uint32_t address)
{
    return address == 0x000CD6BCu || address == 0x00626900u || address == 0x00630538u;
}
}
