# Building and testing by hand

The app (**Infam2-Ounce Setup**, `switch2/app`) does all of this for you. This page is for people who want to work on the port, or who
build on Linux.

> Do not share what you build. The lifted code, the NROs, EBOOTs, PGO profiles and `profile-*.bin` files are all made from the game.

## What you need

| | |
|---|---|
| Your copy of inFAMOUS 2 | A decrypted disc copy (the folder that holds `PS3_GAME`), an `.iso`, the PSN folder, or its `.pkg`. |
| A PC | Windows with [Git for Windows](https://git-scm.com) (Git Bash) or Linux, with [Docker](https://www.docker.com), Python 3.8 or newer and about 40 GB free on the PC's own drive, only for the build (about 55 GB with an `.iso` or a `.pkg`, which is unpacked there). Each lifted code unit takes several GB of RAM to compile, so give Docker as much memory as you can. |
| A Switch 2 running kaiHEN | A microSD card with about 16 GB free and the homebrew menu. |

## Build

The app does not use Docker on Windows: it runs the same image and the same steps in a WSL distribution of its own, in `work/linux`
(`switch2/app/linux.py`; `INFAM2_DOCKER=1` makes it use Docker instead). By hand, Docker is the simple way.

Every compile step runs inside the build image, so the PC needs nothing but Docker, bash and Python. Run the commands from the root of the
checkout, in Git Bash (Windows) or a Linux shell.

```bash
# 1. The build images (once).
git clone https://github.com/ouncebrew/ounce-devkit && (cd ounce-devkit && docker build -t ounce-devkit .)
docker build -t inf2-switch2 switch2/docker

# 2. Your game: Sony's update, the decrypted program and three firmware modules (once). No RPCS3 is needed.
python switch2/tools/prepare.py --source <folder, .iso or .pkg> [--update <folder or .pkg>] [--key <.dkey, .ird or .rap>]

# 3. Sources, glslang, the movie decoder, the translated game, every object, and the NROs.
switch2/build.sh all
```

`pip install pycryptodome` makes step 2 much faster. `build.sh all` runs `deps glslang bink lift compile link`, and each can be run alone
(`switch2/build.sh compile`). `JOBS=<n>` sets how many compile jobs run at once (default 3; lower it if Docker runs out of memory). After a
change to the engine, the natives or the Horizon layer, `compile` and `link` are enough. A new hook, or a file added to or taken from
`switch/natives`, needs `lift` again.

The NROs land in `work/out-switch2/`: `Infamous2Recomp-286.nro`, and `Infamous2Recomp-286-quiet.nro`, the same program with fewer logs.

## Put it on the card

```bash
switch2/scripts/sdcard.sh <card root, e.g. F:> --game <the folder that holds PS3_GAME, or your NPUA80638 folder>
switch2/scripts/sdcard.sh <card root> --program-only      # later, for a new build
```

This puts the NROs into the card's `switch/` folder and creates `switch/infamous2-port/` with the EBOOT, `env.txt`, `logs/` and the game's
data (about 14 GB). It never deletes or overwrites game data that is already there.

## Settings

Every setting is a line in `switch/infamous2-port/env-286.txt`, copied from `env.txt` at the first start. The two menus write the same file.
[`switch/env.txt.example`](../switch/env.txt.example) and [`switch2/env-switch2.txt`](../switch2/env-switch2.txt) explain the lines.

| Setting | |
|---|---|
| `HZ_DEV=1` | The test tools: the 60-second log (hold ZL + ZR for 1.5 s), and the build's own switches in the start menu. |
| `HZ_MODE=desempenho\|qualidade\|avancado` | The picture mode. Above 720p the game needs a charger and a first start in the process (`HZ_REOPEN_1080=1` lifts the second, to work on it). |
| `HZ_DETAIL_CULL=<0..0.2>` | Hides objects that look smaller than this. `HZ_CULL_NEAR=<m>` spares everything that close to Cole. |
| `HZ_DETAIL_STEP=<0..8>` | The game's own detail ladder as a floor. 0 = full detail. |
| `HZ_DETAIL_LOD=<0.1..1>` | Scales the distance at which objects get detailed. Lower is faster but brings pop-in close. |
| `HZ_DETAIL_SHADOWS=<0..4>` | Sun-shadow cascades as a ceiling, -1 = all. |
| `HZ_FPS_HUD=desligado\|simples\|medio\|completo` | The overlay. |
| `PS3RECOMP_AA=off\|fxaa\|smaa` | Edge smoothing. |
| `HZ_DIARY=0` | No session diary. |
| `HZ2_CPU_MHZ=1702` | Asks for the CPU's boost clock. |

## Faster build with profile-guided optimisation (optional, +6%)

A PGO build lets the compiler lay out the code by how the game actually runs on the console. On the busy street it
raised the base frame rate from 23.4 to 24.9 fps (frame time p50 42.6 to 40.1 ms). The profile is made from the
game, so it is not in this repository: you train your own, which takes one extra build and about half an hour of
play.

```bash
# 1. The training build: counts how often each piece of code runs. It is slower than a normal build; that is expected.
SWITCH2_PGO=gen switch2/build.sh compile && SWITCH2_PGO=gen switch2/build.sh link
#    -> work/out-switch2/Infamous2Recomp-286-pgo.nro, shown as "inFAMOUS 2 port (PGO training)"
```

2. Copy `Infamous2Recomp-286-pgo.nro` into the card's `switch/` folder, next to the other NROs.
3. Launch **inFAMOUS 2 port (PGO training)** and play for 20 to 30 minutes in the places that are slow: the busy
   city, fights, climbing, powers. The counters are written to `switch/infamous2-port/logs/pgo.profraw` every 60
   seconds, so the last minute before you quit may be missing. That is fine.
4. Copy `logs/pgo.profraw` from the card to `work/pgo/` in the checkout (several training sessions can be merged:
   give them different names), then merge them into one profile:

```bash
switch2/build.sh shell
/opt/llvm/bin/llvm-profdata merge -o work/pgo/inf2.profdata work/pgo/*.profraw
exit
```

5. The optimised build (a full compile again; the training and optimised builds have build trees of their own, so
   the normal one is kept):

```bash
SWITCH2_PGO=use:/src/work/pgo/inf2.profdata switch2/build.sh compile
SWITCH2_PGO=use:/src/work/pgo/inf2.profdata switch2/build.sh link
```

It makes the usual `Infamous2Recomp-286.nro` and `-quiet.nro`; copy them to the card. A few lifted code units make
clang crash when the profile is applied. `compile.sh` rebuilds those few without the profile and marks them
`PGO-FALLBACK` in the build log. Retrain after you change the code, or the profile goes stale.

## Frame generation (optional)

The port can add interpolated frames with [lsfg-vk](https://lsfg-vk.dev) and the shaders from your own copy of
Lossless Scaling's `Lossless.dll`. It raises the frame count, not responsiveness, and in this game it shows artifacts
around the HUD, the crosshair and explosions. It is off by default.

1. Build the backend: `git clone https://git.lsfg-vk.dev/lsfg-vk-archive work/lsfg-vk`, then
   `git -C work/lsfg-vk checkout v2.0.0-dev && git -C work/lsfg-vk apply ../../switch2/lsfg/lsfg-vk-switch.patch`, then `switch2/build.sh lsfg`.
2. Run `switch2/build.sh link` again. The NROs are now `Infamous2Recomp-286-fg.nro` and `-fg-quiet.nro`, shown as
   **inFAMOUS 2 port (frame gen)**.
3. Put your own `Lossless.dll` at `switch/infamous2-port/lsfg/Lossless.dll` on the card, and turn frame generation
   on in the settings menu (or `PS3RECOMP_LSFG=1` in `env-286.txt`).

lsfg-vk is GPL-3.0, so a build that links it is GPL-3.0 too. Keep it to yourself, and never share `Lossless.dll`.

## Testing over FTP

With an FTP server running on the console, `switch2/tools/live.sh <console ip:port>` reads the live logs and sends
settings while you play: `status`, `tail [N] [log]`, `cmd 'KEY=VALUE'` (applied in the game within a second),
`mark 'TEXT'` and `ls`. `playlog.tsv` in `logs/` records fps, frame-time percentiles and draw counts every second.

## How it works

| Part | |
|---|---|
| `engine/`, `base/`, `natives/` | The ps3recomp engine and the PC port's game code and native SPU jobs, shared with the PC and Switch 1 builds. |
| `switch/horizon/` | The Horizon layer from the Switch 1 build: threads, TLS, audio, input, window, logs, the sampling profiler. |
| `switch2/horizon2/` | The kaiHEN layer: the guest's 4 GB window carved from the heap (kaiHEN refuses the process-memory calls the Switch 1 build used), a second malloc arena, live logs, the CPU clock (`hz2_clocks.c`). |
| `switch/horizon/src/hz_menu.c` | The in-game settings menu (input thread, live apply, save to env.txt); drawn by `engine/libs/video/vk_switch_fps.inc`. |
| `switch/horizon/src/hz_launcher.c`, `hz_ui.c`, `hz_storm.c` | The start menu (its picture is drawn by the CPU) and the three picture modes (`s_modes`). |
| `switch/horizon/src/hz_perf.c`, `hz_capture.c`, `hz_diary.c` | The overlay, the 60-second log and the session diary. |
| `switch2/horizon2/hz2_dock.c` | Docked mode in handheld: the GPU at the dock's rate with external power, and as far as the CPU allows without. |
| `natives/main/switch/` | The main thread's functions rewritten in C++ (from the PC port v0.7), chosen in `switch_rows.h`. |
| `switch/horizon/src/hz_tls.c` | The sampling profiler also walks call chains (`HZPROF2`). |
| `switch2/scripts/` | The container build: `deps`, `glslang`, `lift`, `compile` (with PGO modes), `link` (libounce, OunceVK), `lsfg`, `pgo_rt.sh` (compiler-rt's profile runtime for the console), `sdcard.sh`. |
| `switch2/probe/` | A hardware probe NRO (`switch2/build.sh probe`) that reports what kaiHEN allows. |

The game threads are spread over all six cores, the decals read their G-buffer targets in place (GPU 65 to 38 ms a
frame in the city), and the Edge Geometry culling runs on the SPU threads as on the PS3.

The history of every version is in [`switch2/VERSOES.md`](../switch2/VERSOES.md) (Portuguese).
