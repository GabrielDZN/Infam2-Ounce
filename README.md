<div align="center">

![Infam2-Ounce: inFAMOUS 2, rebuilt to run natively on Switch 2](docs/banner.jpg)

# Infam2-Ounce: inFAMOUS 2 on Nintendo Switch 2

**Your own PS3 copy of inFAMOUS 2, rebuilt as a native Switch 2 homebrew program.**<br>
No emulator on the console. Up to 60 fps, a settings menu inside the game, and an app that builds it all for you.

[![Beta](https://img.shields.io/badge/status-beta-f2b200)](#where-it-stands)
[![Switch 2 with kaiHEN](https://img.shields.io/badge/Switch%202-kaiHEN%20homebrew-E60012?logo=nintendoswitch&logoColor=white)](#what-you-need)
[![With a charger: about 50 fps, up to 60](https://img.shields.io/badge/with%20a%20charger-about%2050%2C%20up%20to%2060%20fps-1baf7a)](#how-fast-it-runs)
[![On battery: about 40 fps](https://img.shields.io/badge/on%20battery-about%2040%20fps-1baf7a)](#how-fast-it-runs)
[![Renderer: Vulkan](https://img.shields.io/badge/renderer-Vulkan%20(OunceVK)-AC162C?logo=vulkan&logoColor=white)](docs/BUILDING.md#how-it-works)
[![License: MIT](https://img.shields.io/badge/license-MIT-2a78d6)](LICENSE)

**[Leia em português](LEIA-ME.md)**

<a href="../../releases/latest"><img alt="Download the app for Windows" src="https://img.shields.io/badge/Download-app%20for%20Windows-f2b200?style=for-the-badge&logo=windows&logoColor=black" height="48"></a>

</div>

![Riding the rails at 54 fps](docs/shots/hero.jpg)

*On the rails in New Marais: 54 fps at 720p, with a charger.*

> **Nothing of the game is in here, and there is no ready-made `.nro`.** You build the program on your PC, from your own copy of the game.
> What comes out holds the game, so it is yours alone: please don't share it. [Why?](#faq)

## See it run

These pictures come from a real Switch 2, in handheld mode, in Performance at 720p. The number in the corner is the port's own overlay. Each pair is
the same spot, seconds apart.

| On battery | With a charger |
|:-:|:-:|
| ![A fight at 39 fps](docs/shots/fight-battery.jpg) | ![The same fight at 55 fps](docs/shots/fight-charger.jpg) |
| A fight: **39 fps** | **55 fps** |
| ![From the top of the cathedral, 34 fps](docs/shots/cathedral-battery.jpg) | ![The same view at 56 fps](docs/shots/cathedral-charger.jpg) |
| The top of the cathedral: **34 fps** | **56 fps** |
| ![A street at 36 fps](docs/shots/street-battery.jpg) | ![The same street at 50 fps](docs/shots/street-charger.jpg) |
| A street: **36 fps** | **50 fps** |

On battery the game normally starts at 540p, which is faster: about 40 fps. [All the numbers](#how-fast-it-runs).

## What this version adds

The port began as [Bryce4643's Switch 2 fork](https://github.com/Bryce4643/infamous2-port-NX), which ran the city at 23 to 30 fps. This is
what came on top:

- **More frames.** Work that sat on one processor core is now spread over several, 167 of the game's busiest functions were rewritten, and
  the program is compiled with what it learned from a real play session.
- **Docked mode in your hands.** With external power, the graphics chip runs at its dock speed. It turns on by itself.
  [What that means for your battery](#docked-mode-and-your-console).
- **Small things step aside.** Objects too small to notice are no longer drawn. In the heaviest spot we found, that took the game from
  **24 to about 45 fps**. What stands close to Cole always stays.
- **Two picture modes**, Performance and Quality, picked in a start menu with rain, thunder and touch support.
- **An overlay in three sizes:** frame rate only, or with frame time and play time, or everything down to each processor core.
- **Disc copies work.** The fork needed the digital version and RPCS3. Now a disc copy is enough, and RPCS3 is not needed.
- **Cheats.** The PC port's 24, in a tab of the in-game menu: health, energy, jump, powers, karma, flight, saved spots.
- **Little comforts:** skip cutscenes by holding **+**, rumble as strong as you like, Switch 2 buttons in the game's hints, and a clean way
  back to the homebrew menu.
- **It keeps a diary.** Every session is written down on your card, second by second, so a problem can be found instead of guessed.

| A heavy view on battery, every small object kept: **25 fps** | The same view, small objects hidden: **31 fps** |
|:-:|:-:|
| ![Before](docs/shots/cull-off.jpg) | ![After](docs/shots/cull-on.jpg) |

## The picture

| | Performance | Quality (test) |
|---|:-:|:-:|
| Drawn at | 720p, or 540p on battery | 1080p |
| Aims for | **up to 60 fps** | 40 fps (34 on average for us) |
| Charger | not needed | needed |
| Screen | 120 Hz with VRR | 120 Hz with VRR |
| Best for | playing now | a sharper picture |

Both have full sun shadows, FXAA, slightly less detail far away, and small distant objects hidden. In the menu's **Advanced** section you can change each
setting yourself.

> [!IMPORTANT]
> **Quality only starts at 1080p when the game is opened for the first time.** If you quit and open it again, the game says so and starts in Performance. To go
> back to 1080p, close everything with HOME and open the homebrew menu again. Without a charger it starts in Performance too.

**Why that rule?** In 0.2.2 our console **switched itself off twice** at 1080p, and one more session closed by itself. All three were sessions where the game had
been opened again without closing it with HOME, and in all three the graphics chip failed to get memory. The three sessions we know were a
first opening ran without a problem, one of them for 12 minutes. Since 0.2.4 the game cleans that memory when it closes and when it opens, and in our test
all of it came back. The rule above stays on top of it. We have not proven that this is what switched the console off. If yours ever does it, stop using Quality and [tell us](../../issues).

| On the rails: **30 fps** | Looking down from a tower: **30 fps** |
|:-:|:-:|
| ![1080p: Cole on the rails at night, 30 fps](docs/shots/quality-rails.jpg) | ![1080p: the streets seen from the top of a tower, 30 fps](docs/shots/quality-tower.jpg) |

*1080p, with a charger, in 0.2.2. These two are from an older Quality mode, at 30 fps with more detail, which is gone.*

## How fast it runs

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/fps-dark.svg">
  <img alt="Same spot, on battery and with a charger, 720p: top of the cathedral 34 and 56 fps, a fight 39 and 55, the rails 35 and 54, a street 36 and 50" src="docs/fps-light.svg" width="760">
</picture>

Averages, measured on one Switch 2 in handheld mode with the port's own logs:

| Where | Picture | Version | Frames per second |
|---|---|:-:|:-:|
| Around the city, **with a charger** | 720p, docked mode | 0.2.0 | **about 50, up to 60 in lighter places** |
| Around the city, **on battery**, a session of 85 minutes | 540p | 0.2.4 | **39** |
| Around the city, on battery, **built with the setup app** | 540p | 0.2.4 | **37** |
| Around the city, on battery, lighter settings | 540p | 0.1.8 | 44 |
| Around the city, on battery | 720p | 0.2.0 | 34 |
| The heaviest spot we found | 720p, docked mode | 0.1.2 | 24, or **44 to 46** with small objects hidden |
| Around the city, **Quality mode**, 26 minutes in four sessions | 1080p, with a charger | 0.2.2 and 0.2.4 | **34** |
| Walking through the city | 1080p, docked mode | 0.1.1 | 36 |
| The heaviest spot | 1080p, docked mode | 0.1.1 | 24 |

"Docked mode" is the console in your hands with external power connected. The 85 minute session was
under 30 fps for 4% of the time and did not slow down as it went on. The one with lighter settings (one level of sun shadows, half the people, simpler objects far away) is 14 minutes.
The two 720p lines are three to five minutes each, mostly in heavy places.

The resolution is chosen when the game starts: start it on battery for 540p, or with the charger in for 720p.

**Yours may be a little slower.** These come from our own build, which the compiler also tuned with a recording of our play. That recording is made from the
game, so it cannot be shared, and the setup app builds without it. On battery ours gave 39 fps and the one from the app 37, about 5% less. [Make your own](docs/BUILDING.md) if you like.

**It does not hold 60 fps yet.** What stands in the way most of the time is the processor: the game's main task still fills about 90% of one
core. Cutscenes run at 30 fps, as on the PS3. These are averages, and a crowded moment can drop below them.

## Where it stands

This is a **beta**. The game plays, saves, rumbles and quits cleanly. Known problems:

- **Quality (1080p) is a test.** It needs a charger and a first opening of the game. [Here is why](#the-picture).
- **The black screen at the start is fixed**, as far as we can tell: we have not seen it since 0.2.1. If it shows up for you, close the game with HOME,
  open it again and [tell us](../../issues).
- Small objects can pop into view in the distance.
- Handheld is what we play. **In the dock it is not tested yet.**
- **The setup app is new.** We made one complete install with it from zero, on one Windows 11 PC that had WSL already, and played the result. If yours stops,
  [tell us where](../../issues), or build it [by hand](docs/BUILDING.md).
- Only the US disc has been played by us. See [which copies work](#what-you-need).

## What you need

**To play**

| | |
|---|---|
| A Switch 2 with [kaiHEN](https://github.com/ouncebrew/kaihen) | It must already run homebrew. This project does not help with that part. |
| A microSD card | About 16 GB free. **That is all the card needs.** |

**To build it, once, on your PC**

| | |
|---|---|
| Your copy of inFAMOUS 2 | A folder with `PS3_GAME`, an `.iso`, or a `.pkg`. An encrypted `.iso` needs its disc key (`.dkey` or `.ird`). |
| A PC with Windows | Windows 10 or 11, 64-bit. |
| Free space **on the PC** | About 40 GB, on an NTFS drive; about 55 GB if your copy is an `.iso` or a `.pkg`, which is unpacked there. **This is not space on the microSD card**: it is only for Windows to build the game, and the app's **Free up space** button deletes the build tools afterwards. Version 0.2.4 of the app still shows 65 GB, more than it needs: it starts with 35 GB or more. |
| Memory | 8 GB at least, 16 GB or more is much better. |
| WSL | Part of Windows itself. If it is off, the app shows a button that turns it on; restart the PC after that. Nothing else has to be installed: the tools stay in the app's folder, and a button deletes them when you want. |
| An internet connection | For the build tools, and Sony's own update files. |

**Which copy?**

| Copy | |
|---|---|
| BCUS98125 (USA disc) | ✅ Played on the console by us |
| BCES01143, BCES01144 (Europe), BCES01229 (Turkey), BCAS20181 (Asia) | Should work: the same game code. **Not tested yet** |
| NPUA80638 (USA, digital) | The fork this port started from was made with it. Not tested by us yet. Needs your `.rap` license |
| NPEA00318 (Europe, digital) | Should work. **Not tested yet.** Needs your `.rap` license |

## Install in 3 steps

![The app](docs/shots/app.jpg)

1. Download the app from the [latest release](../../releases/latest), unpack the whole zip into a folder of its own, and start
   **Infam2-Ounce Setup**. Windows may ask first, because the program is new and not signed: click *More info*, then *Run anyway*.
2. **Choose your game**, then **choose your microSD card** (or any folder, to copy it over yourself). You can leave the update field empty:
   the app gets the update from Sony's own server.
3. Press **Start** and wait. The first time takes about 30 to 60 minutes on a PC with 4 cores, plus the downloads. Later versions take a few
   minutes: the app finds the build it made before, and the game already on your card, and only does what changed. *Build everything from scratch* is
   there for when you want it.

If it stops, it says why, and it goes on from there the next time. Your copy of the game is only read, never changed.

Linux, or no app? [docs/BUILDING.md](docs/BUILDING.md) has every step by hand.

## Playing

1. On the console, open any game while you **hold R**. The homebrew menu comes up with all of the memory, and the port needs it.
2. Pick **inFAMOUS 2 port**. The start menu opens; press **+** to play.

| Buttons | |
|---|---|
| **L + R + ZL + ZR**, or **+** and **−** together | The menu inside the game: picture, world detail, effects, overlay. Changes show at once. |
| **R**, in that menu | The cheats. **L** goes back to the settings. What changes your save at once asks for A twice: copy your save first. |
| **L3 + R3** together | Takes a screenshot straight from the GPU, without loss. It goes to `switch/infamous2-port/prints`. |
| **+**, held for a second | Skips a cutscene. |

The menus follow the console's language: English, Portuguese, Spanish, French, Russian and Simplified Chinese. They work perfectly
on our console. Only one person has tried them, so if a phrase sounds odd in your language, [tell us](../../issues).

To leave, use **Quit game** in that menu, or HOME. Your saves are in `switch/infamous2-port/game` on the card, and an update leaves them alone. Each save also has a copy in
`Infamous2savebackup`, at the root of the card, with the one before it beside it (`.old`). In our 0.2.2 test, the copy was made at the first save. If the port's folder is ever deleted, install the game again and the copies come back by themselves, as five of ours did on the console.

### Docked mode and your console

Docked mode raises the graphics chip from 561 to 1007 MHz, the same speed Nintendo uses in the dock. **It needs external power**, and it turns on
by itself when the console sees some. There is nothing to switch on. A PC's USB port is enough for the console to notice.

On battery, the chip and the memory stay at the console's normal handheld speed. Anything above it, even one small step, makes the console run
the processor at half its speed, and the game drops under 30 fps. The port keeps them there, and the Performance mode opens at 540p instead of
720p.

- With a PC's USB port the battery still goes down, close to 1% a minute in a short measurement. With a wall charger it went up while playing.
- On battery alone, we measured about 45% an hour in 0.2.4, which is a little over two hours on a full charge.
- It switches itself off when the battery is falling and under 20%, or when the console reaches 80 °C. It comes back when things are fine.
- The speed goes back to normal when you quit the game.

It is on by default, because the game needs it. **You use it at your own risk**, and the same goes for running homebrew at all: a modified
console can be banned from online play, and an exploit can go wrong.

## Something went wrong?

The port keeps a diary of every session, in `switch/infamous2-port/logs` on the card. No names, accounts or serial numbers go in.

| File | |
|---|---|
| `partida-….tsv` | Every second: frame rate, cores, graphics chip, memory, temperature, battery, and where Cole stood. |
| `resumo-….txt` | The same in words, every five minutes. |
| `queda-….txt` | What was left after a session that did not end the normal way. |

- **In the app:** choose the card and press the logs button. You get one `.zip` with a readable report, and names and folders of your PC are
  taken out.
- **On the console:** after a crash, the next start tells you, and shows a code to scan with your phone. It opens a report that is already
  filled in. Nothing is sent by itself. In 0.2.2, a real crash on our console wrote its report file by itself.

Then open an [issue](../../issues/new/choose) and drop the `.zip` in. That is the best help you can give.

## FAQ

**Why is there no ready-made `.nro`?**<br>
An emulator has no game inside; this does. The `.nro` is the game's own program, translated for the Switch 2. Sharing it would be sharing the
game. So everybody builds their own, and nobody should pass theirs on.

**Is this an emulator?**<br>
No. The game's PS3 code is translated to C on your PC and compiled for the console's processor. Its graphics are drawn with Vulkan.

**Will I get 60 fps?**<br>
Not steadily, not yet. With a charger the game reaches 60 in lighter places and averages about 50. On battery it averages about 40, and VRR keeps that smooth. [Here are the real numbers](#how-fast-it-runs).

**Where do I get the game?**<br>
From your own disc or your own purchase. RPCS3's guide shows [how to copy a disc](https://rpcs3.net/quickstart#dumping_drives). Please don't
ask for copies here.

**Is the game's update needed?**<br>
Yes, but the app downloads it from Sony by itself. If you have it already, you can point the app at it.

**Which languages does the game speak?**<br>
The ones on your copy. You pick the voices and the subtitles separately, in the start menu.

**Does it work on the first Switch?**<br>
Not this one. For that, see [4evry1's port](https://github.com/4evry1/infamous2-port-NX). For the PC, see
[SamiEnazi's](https://github.com/SamiEnazi/infamous2-port).

**How do I update?**<br>
The app looks for a new version every time it opens and shows what changed. Click **Update now**, then **Start**. Saves and settings stay.

**How do I remove it?**<br>
Delete `switch/infamous2-port` and `switch/Infamous2Recomp-286.nro` from the card, and the app's folder from the PC. Your saves stay in `Infamous2savebackup`, for the day you install it again.

## Roadmap

**Done**
- [x] Disc copies, without RPCS3
- [x] Drawing work spread over several cores, and 167 rewritten functions
- [x] 1080p output with FSR 1
- [x] Docked mode on external power
- [x] The processor at full speed on battery
- [x] The PC port's cheats in the in-game menu
- [x] Hiding small far objects, and people far away thinking less often
- [x] Start menu, in-game menu, cutscene skip, rumble, clean exit
- [x] Menus in six languages
- [x] A copy of every save in a second folder
- [x] Session diary, and a report file after a crash
- [x] The setup app: a complete install from zero, on one PC so far
- [x] The black screen at the start: not seen since 0.2.1

**Ready in our test builds** (not in 0.2.4; they come with the next public version)
- [x] Distant sun shadows are kept for a few frames instead of being redrawn every time: standing in the same spot on battery, from 37 to 42 fps at 540p
- [x] A confirms and B goes back in the game's own menus, like everywhere else on the Switch
- [x] Battery percentage and time left, in the medium and full overlay
- [x] The setup app says if you have the newest version and updates with one click
- [x] As many saves as you like, in a list with a picture, karma, play time, progress and trophies for each one
- [x] Trophy pop-ups with the trophy's own icon, and a new sound inspired by the PS3's
- [x] The PC port's newer cheats: every karma boost at once, and the colour of the lightning
- [x] "Unlock all powers" that stays after you save and load
- [x] Animated trophy notices, with a full-screen show for the platinum
- [x] The trophy's moment saved as a 30-second video in the console's Album

**Being tested now**
- [ ] Less stutter as the city loads: a block comes in over several frames instead of one
- [ ] Sharp sun shadows that can reach further
- [ ] Two sharper modes, no longer marked as a test: Balanced (900p, up to 60 fps) and Quality (1080p, up to 40 fps). 1080p ran for 28 minutes without a fault. They need a charger, and the game closed with HOME before you open it

**Known problem**
- [ ] The Lightning Tether does not attach to walls. The next version records each step of it, to find out why

**Planned for 0.4.0**
- [ ] **FSR 2, then FSR 3.1, in the picture modes.** Performance at 540p and 60 fps, Balanced drawn at 720p and shown at 1080p, at 40 fps, and Quality at a full 1080p with FSR only as anti-aliasing (the idea of DLAA)
- [ ] HD textures, with the PC port's pack (a separate download)
- [ ] **Motion controls**: fine aiming by moving the console or the controller, and a firm swing to hit with the Amp
- [ ] **A new in-game menu**, livelier and better looking, in the style of the PC port's: groups on the side, switches and sliders, a short explanation of each setting, and the game still visible behind it

**Planned**
- [ ] A steady 40 fps with VRR on battery, then closer to 60: less work for the game's main task
- [ ] Bigger, sharper subtitles, with a choice of size
- [ ] Much smaller logs, and a battery saver with the screen at 60 Hz
- [ ] Objects that come into view more softly
- [ ] Lighter loading
- [ ] A dock profile, starting at 1440p
- [ ] A list of your trophies
- [ ] The game's own DLC (outfits, Amps, powers), for those who have its files
- [ ] A list of mods with an on/off switch
- [ ] HD Rumble that feels like a Switch 2 game

**On hold:** frame generation with LSFG (your own copy of Lossless Scaling). It runs in our test builds, from 30 to 60 fps, but Cole looks doubled when the camera turns. 40 fps with VRR looked better, so that comes first.

**Not possible:** DLSS. NVIDIA's official version needs a part that exists only in its PC driver, so it does not start in homebrew.

## Credits

This port stands on other people's work:

- **[Bryce4643/infamous2-port-NX](https://github.com/Bryce4643/infamous2-port-NX)**: the first Switch 2 port, which this one started from: the
  kaiHEN layer, the memory window, the container build, the in-game menu (MIT).
- **[SamiEnazi/infamous2-port](https://github.com/SamiEnazi/infamous2-port)**: the native PC port of inFAMOUS 2
  and its maintained ps3recomp engine (`engine/`), which this whole build is made from (MIT).
- **[4evry1/infamous2-port-NX](https://github.com/4evry1/infamous2-port-NX)**: the Switch 1 port, whose Horizon
  layer, aarch64 work and NEON SPU paths this build is based on (MIT).
- **[ps3recomp](https://github.com/sp00nznet/ps3recomp)** by Ned Heller / sp00nznet and its contributors, and
  **[Noah Peterson's fork](https://github.com/NoahBPeterson/ps3recomp)**: the recompiler and runtime (MIT; full
  license in [`engine/LICENSE`](engine/LICENSE), contributors in `engine/CONTRIBUTORS.md`).
- **[erikomis/infamous2-recomp](https://github.com/erikomis/infamous2-recomp)** by Erik Martins: the port the PC
  port started from, kept as `base/` (MIT; [`base/LICENSE`](base/LICENSE), [`base/CREDITS.md`](base/CREDITS.md)).
- **[ThiagoFraga761/infamous2-pc](https://github.com/ThiagoFraga761/infamous2-pc)**: the native versions of the
  game's heaviest SPU jobs in `natives/spu/` (Edge geometry kernels, BSP clipper, render-list builder) and lighting
  work (MIT; his notice is kept in each file).
- **[ouncebrew](https://github.com/ouncebrew)**: kaiHEN, ounce-devkit, libounce and OunceVK, which make Switch 2
  homebrew possible.
- **bungholio** and [ArtemisPS3](https://github.com/bucanero/ArtemisPS3), **L_**, **tiffsomniac** and **Yahfz**:
  the cheat codes, patches and mod format behind the engine's cheats, mods and culling options (see
  `cheats/NOTES.md`).
- **[RPCS3](https://github.com/RPCS3/rpcs3)** and its team: their research
  taught much of what the port knows about the PS3. No RPCS3 code is included (RPCS3 is GPL).
- [devkitPro](https://devkitpro.org), [LLVM](https://llvm.org), [SIMDe](https://github.com/simd-everywhere/simde)
  (MIT), [glslang](https://github.com/KhronosGroup/glslang), [SDL2](https://libsdl.org) headers, SMAA, AMD
  FidelityFX FSR 1 / CAS, NVIDIA FXAA 3.11 and the other libraries in `engine/third_party/`, each under its own
  license.
- Fonts: the menus' letters are cut from fonts under the [SIL Open Font License 1.1](https://openfontlicense.org), named in
  `switch/horizon/src/hz_ui_font.inc`.

The first Switch 2 work is by Bryce4643, written with [Claude Code](https://claude.com/claude-code).

Infam2-Ounce is made by [GabrielDZN](https://github.com/GabrielDZN): the disc support, docked mode, the picture modes, the menus, the overlay, the
diary, the app and the console tests. Its code is
written with [Claude](https://claude.com/claude-code), too.

## Legal

This is a fan project for people who own the game. It is not affiliated with or endorsed by Sony Interactive
Entertainment, Sucker Punch Productions or Nintendo. *inFAMOUS* is a trademark of Sony Interactive Entertainment
LLC; Nintendo Switch is a trademark of Nintendo.

This repository contains no game assets, firmware or keys. Everything game-specific is read from your own copy on
your own PC. Do not share builds of the game, or files taken from it.

The code in this repository is MIT-licensed (see [`LICENSE`](LICENSE)). The engine (`engine/`) and the port base
(`base/`) keep their own MIT licenses and copyright notices. The libraries in `engine/third_party/` keep theirs;
`engine/third_party/rl_achievements` is under the Recomp Achievements License 1.0, not MIT.
`switch2/lsfg/lsfg-vk-switch.patch` is a patch to lsfg-vk and is GPL-3.0 like it.
