<p align="center"><img src="docs/banner.jpg" alt="Eat Lead Recompiled - native PC port" width="100%"></p>

# Eat Lead Recompiled

<p align="center">
  <a href="https://ko-fi.com/zonehammer"><img src="docs/ko-fi.svg" alt="Brought back a favourite? These ports are free. If you're having fun, buy me a coffee and help fuel the next one: ko-fi.com/zonehammer" width="100%"></a>
</p>

A native Windows port of **Eat Lead: The Return of Matt Hazard** (Xbox 360, 2009, Vicious Cycle /
D3 Publisher) made by **static recompilation**: the game's PowerPC code is translated to C++ and
compiled for x64, then run on a small runtime that plays the part of the console. Graphics and audio
use [Xenia](https://github.com/xenia-project/xenia)'s GPU and audio emulation; the recompiler is
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp).

It is built on the runtime, launcher and tools of
[Lost Planet 2 Recompiled](https://github.com/zonehammer/LostPlanet2-Recomp),
[Stranglehold Recompiled](https://github.com/zonehammer/Stranglehold-recomp),
[Fracture Recompiled](https://github.com/zonehammer/fracture-recomp),
[Dark Sector Recompiled](https://github.com/zonehammer/darksector-recomp),
[Fight Night Champion Recompiled](https://github.com/zonehammer/fightnight-recomp),
[Conan Recompiled](https://github.com/zonehammer/conan-recomp) and
[WET Recompiled](https://github.com/zonehammer/wet-recomp).

**This repository contains no game data.** You need your own copy of Eat Lead for
Xbox 360. The build extracts your disc and generates the C++ on your machine; nothing
derived from the game is ever committed.

## Status

Work in progress. It boots, plays its movies, saves and loads, and plays the first levels with sound.
The whole game has not been played through yet.
[Releases](https://github.com/zonehammer/eatlead-recomp/releases) have the installer.

Not tested yet: later levels, playing on Linux, a handheld PC, and the `EatLeadSetup.exe`
installer. Online play is not supported.

Known limits:
- Above 30 FPS, scripts in later levels may still run too fast in places. If something does, please
  report where.
- God mode stops hits. Falls and scripted deaths have not been checked.
- Slow motion, turrets and boss fights have not been checked at high frame rates or with the mouse.

### What's new in 0.2.0

- **Correct game speed at every frame rate:** the game was built for 30 FPS and ran faster above it.
  Movement, reloading, turning and the combat timers found so far now run at the same speed at 30, 60
  and 144 FPS, also when the rate changes in the middle of a level.
- **True 1:1 mouse aim:** the mouse turns the camera by its exact angle, with no dead zone, curve or
  speed limit, also while aiming. "Native mouse look" turns it off.
- **New comic look** for the launcher and the F1 menu: sound effects, flying shells and a wisecrack
  from Matt for every section. The F1 menu has a window onto the running game, so an option shows its
  effect as it changes.
- **God mode**, and infinite ammo no longer covers the enemies' guns.
- **Keyboard:** R reloads now, C changes shoulder. Keys you set yourself are kept.

### What's new in 0.1.0

- First release.
- **Launcher and F1 menu** drawn in 3D in the game's own style, fully usable with a controller.
- **Field of view** slider, widening the play camera where the game builds its view.
- **HD button prompts** for Xbox, PlayStation and keyboard / mouse, in the launcher and F1 menu.
- **Infinite ammo** cheat on its own Cheats page.

## Features

- **Resolution:** 720p, 1440p or 4K, in a window or fullscreen, with bilinear, AMD CAS, AMD FSR or
  NVIDIA NIS scaling, FXAA or SMAA, and 16x texture filtering.
- **Frame rate:** 30 (the original), 40, 60, 120, 144, 165, 240, 360 or your monitor's, at the same game
  speed.
- **Field of view:** 60 to 120 degrees (the game's own is 75).
- **Button prompts:** Xbox, PlayStation or keyboard and mouse, drawn in HD.
- **Controllers:** Xbox, PlayStation and others through SDL2, with rumble.
- **Keyboard and mouse:** 1:1 mouse aim, and every key can be changed.
- **F1 menu and launcher:** made to match the game, controller-driven. Every setting is in both.
- **Cheats:** god mode and infinite ammo. Off by default, and they can be switched in the middle of a level.
- **Picture:** brightness, contrast, gamma, colour and optional screen filters.
- **Saves** are kept in `game\hdd`, with automatic backups.
- A shader cache, a controller test and a bug report button.

## Installing (Windows 10/11, 64-bit)

1. Download `EatLeadSetup.exe` from the
   [latest release](https://github.com/zonehammer/eatlead-recomp/releases/latest).
2. Run it and choose your own Eat Lead (Xbox 360) disc image. It downloads the build tools and
   builds the game on your PC, so allow about 12 GB of free space and some time.

The installer is new for this game and has not been tried on a clean PC yet. If it fails, build by
hand as below and please report it.

## Building by hand (Windows 10/11, 64-bit)

1. Install [Python 3](https://www.python.org/downloads/) (tick "Add python.exe to PATH"),
   [Git for Windows](https://git-scm.com), CMake and Ninja (`pip install cmake ninja`) and
   the latest **llvm-mingw** release (`llvm-mingw-<date>-ucrt-x86_64.zip` from
   [github.com/mstorsjo/llvm-mingw/releases](https://github.com/mstorsjo/llvm-mingw/releases)),
   unzipped to `C:\` or with its `bin` folder on your `PATH`.
2. Build (about 12 GB of free space):

   ```bat
   git clone https://github.com/zonehammer/eatlead-recomp.git
   cd eatlead-recomp
   python tools\build.py --iso "D:\path\to\Eat Lead.iso"
   ```

   This fetches the submodules, extracts the disc into `game\extracted`, recompiles
   `default.xex` into `generated\ppc` and builds everything.
3. Run `build\runtime\EatLeadLauncher.exe` (settings, then Play) or
   `build\runtime\EatLeadRecomp.exe`. Problems: include `eatlead.log` (next to the exe).

## How it works

1. `tools/prepare_game.py` extracts the disc into `game/extracted/`.
2. A patched XenonRecomp translates `default.xex` into C++ files in `generated/ppc/`,
   guided by `config/EL_config.toml` and `config/EL_switch_tables.toml`
   (`tools/find_jump_tables.py` finds the jump tables, `tools/fix_switch_bounds.py` sizes
   functions whose jump tables run past the analyser's estimate).
3. `runtime/` provides what the console did: guest memory, threads and synchronisation,
   files, input, achievements and the kernel/XAM functions.
4. The GPU commands the game submits run through Xenia's command processor and shader
   translator; XMA audio is decoded by Xenia's decoder and played with XAudio2.

## Credits

- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) (hedge-dev): the recompiler.
- [Xenia Canary](https://github.com/xenia-canary/xenia-canary): the resolve readback /
  downscale and the reference for host occlusion queries.
- [FNC Reborn](https://github.com/whompay/FNCReborn): fixes carried over from Fight Night
  (vector multiply-add rounding, EDRAM ranges).
- [Xenia](https://github.com/xenia-project/xenia): GPU and audio emulation, and the
  reference for the console's behaviour.
- Fonts, under the SIL Open Font Licence: [Bangers](https://fonts.google.com/specimen/Bangers),
  [Anton](https://fonts.google.com/specimen/Anton),
  [Barlow Condensed](https://fonts.google.com/specimen/Barlow+Condensed),
  [Teko](https://fonts.google.com/specimen/Teko) and
  [Saira Semi Condensed](https://fonts.google.com/specimen/Saira+Semi+Condensed).
- [SDL2](https://www.libsdl.org/), [Dear ImGui](https://github.com/ocornut/imgui),
  [FFmpeg](https://ffmpeg.org/), [NVIDIA Image Scaling](https://github.com/NVIDIAGameWorks/NVIDIAImageScaling).

## Legal

Eat Lead Recompiled's own code is released under the [MIT licence](LICENSE); the
third-party projects keep their own licences. This project contains no game code or assets and
is intended for people who own a legitimate copy of Eat Lead. It is not affiliated with or
endorsed by Vicious Cycle Software or D3 Publisher. Eat Lead: The Return of Matt Hazard is a
trademark of its owners.
