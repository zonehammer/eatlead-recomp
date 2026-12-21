# Eat Lead Recompiled: handover sheet

For the next agent picking this up. Started 19 Dec 2026 from a copy of Lost Planet 2 Recompiled 0.2.1
(itself built from Stranglehold, Fracture and the older ports), following the user's recomp playbook.
Nothing is pushed until the user says so. Released: 0.1.0 and 0.2.0 (both 21 Dec 2026).

## 1. What this is

A native Windows port of **Eat Lead: The Return of Matt Hazard** (Xbox 360, 2009, Vicious Cycle's
Vicious Engine, title ID `445007EB`):

- XenonRecomp translates the game's PowerPC code to C++ (`generated/ppc`).
- Our runtime supplies the kernel/XAM layer (`runtime/src/kernel`).
- Xenia's GPU and audio code (`thirdparty/xenia`, patched by `patches/`) renders and plays sound.

Naming: EL for code and switches (`EL_*` environment switches, `GAME_EL`, `el::` namespace), EatLead
for products and files (`EatLeadRecomp.exe`, `EatLeadLauncher.exe`, `EatLeadSetup.exe`,
`eatlead.log`, `eatlead.ini`).

Carried-over game code: Lost Planet 2's hooks stay behind `GAME_LP2` (0, files `lp2_*.cpp`) and
Stranglehold's behind `GAME_JWSH` (0). They compile out. The rename was mechanical, so a comment in
those blocks that says "Eat Lead" may really mean the older game. Eat Lead's own code is in
`el_*.cpp` and `#if GAME_EL` blocks.

## 2. User's PC

- Disc image: `H:\Eat Lead-Recompiled\Eat Lead - The Return of Matt Hazard (USA, Europe) (En,Fr,De,Es,It).iso`
- Repo: `H:\Eat Lead-Recompiled\eatlead-recomp` -> https://github.com/zonehammer/eatlead-recomp
- Work files (decrypted `el.pe`, logs, screenshots, mock-ups): `H:\Eat Lead-Recompiled\_work`
- The user's art: `H:\Eat Lead-Recompiled\Artwork` (icon -> `launcher/game.ico`, banner -> `docs/banner.jpg`).
- Build tools: llvm-mingw at `C:\llvm-mingw-20261020-ucrt-x86_64`, CMake and Ninja from pip.

## 3. Recompile

- Helpers: savegprlr 0x822DD1C0 / restgprlr 0x822DD210, savefpr 0x822DF2A0 / restfpr 0x822DF2EC,
  savevmx 0x822DF340 / 0x822DF3D4 (64), restvmx 0x822DF5D8 / 0x822DF66C (64). No setjmp / longjmp.
- 74 jump tables from `tools/find_jump_tables.py` plus 1 inline; 0 errors.
- Boot fix: the disc reader treats anything but ERROR_IO_PENDING from an overlapped ReadFile as
  fatal; `fs.cpp` returns STATUS_PENDING for files opened without FILE_SYNCHRONOUS_IO_*.
- Game logic is in compiled scripts (data in .rgn / .gam), so the xex has few useful strings.

## 4. Game code we hook

- **Field of view** (`el_fov.cpp`): the play camera is 75 degrees wide, the angle in degrees at
  camera+3516. `sub_8210E450(frustum, h-angle, near, far)` builds the frustum (callers 82135F38,
  821726D0, 821729A8, aiming included); the slider widens that angle, so culling and lights match.
  Widening only the extents read back by `sub_822605A0` left a "triangle box" with things popping
  outside it. Slider 60-120.
- **Script variables:** `sub_821FC1D8(owner r3, descriptor r4, value f1)` stores a float variable of
  a script. The descriptor's low 16 bits of word 0 name the script and are stable; word 1 (hash |
  index) is stable. `el_mouselook.cpp` hooks it and passes every write to `el_cheats.cpp`.
  `EL_VAR_LOG=1` logs every first write and change ("Var new:" / "Var:").
- **Infinite ammo** (`el_cheats.cpp`): the weapon owner's `0212 12D30000` (rounds in the gun) and
  `0212 7A070001` (rounds carried). The script works each from its last stored value, so keeping it
  from going down holds it. Tested in game.
- **God mode** (`el_cheats.cpp`): the player's health is `021C 66FF0001` (175 when full, a hit takes
  10 to 12, 0 is dead), kept from going down the same way. Tested: 50 s in steady gunfire. A death
  that doesn't go through health (a fall, a scripted one) is not checked.
  **Enemies run the same scripts and use the same variables.** `ElPlayer()` (`el_mouselook.cpp`) is the
  character the stick-turned camera follows, and only that one is protected. Enemies' guns carry -1
  rounds, which is how infinite ammo leaves them out. Any new cheat needs the same care.
- **Input:** XamInputGetState fills 0x8244BC28 (48 bytes a pad); `sub_820AE748` makes the processed
  pads at 0x824BACD0 + pad*2116. `sub_8216E468(pad, query, control)` returns a stick value (query 5
  = after the dead zone; control 1 = right X, 3 = right Y). The player's control script reads the
  right stick from lr 0x8224CBDC.

## 5. Frame rate and mouse aim

**Frame rate** (`el_fps.cpp`, its header has the addresses). The engine steps by a fixed number of
1/600 s ticks a frame (20 at 30 FPS). There are two copies: the plain one, which the loops read once
before they start, and one times the time scale, which the level and the scripts use. Both are set
every frame. Measured, 1 s walk: 2.86 at 30 FPS, 3.06 at 144 (5.3 at 60 before the fix).

**Looking** (`el_mouselook.cpp`). The game's scripts are trees of nodes: `sub_821882B0` runs an
assignment (+12 operator, +16 target, +20 expression; virtual +52 reads, +108 writes). The camera's
update (`sub_8222F428`) runs a script event that stores this frame's turn and tilt in degrees in
local variables. That is where the stick's turn is scaled by the frame's length (it was a fixed angle
a frame) and the mouse's exact angle is added. The script then hands the engine the wanted angles,
and `sub_82172020` moves the camera there at 180 degrees a second at most; the mouse's part is
applied to the camera's angle at once, never past the wanted one.
Measured: the stick turns 10.69 degrees in 0.5 s at 30, 60 and 144 FPS; 682 counts turn 45.012
degrees in one frame, also while aiming.

Without the stick: an automatic reload takes 0.63 s at 30 FPS and 0.62 s at 60 (0.32 s at 60 with
`EL_NO_FRAME_STEP=1`).

**Script values that count frames** (`ElScriptFrameStep` in `el_fps.cpp`): a table of variables the
scripts change by a fixed amount every frame, scaled by the frame's length. Five so far, from the first
level and the butcher's shop fight; later levels will have more. To find them, run the same place at
`EL_FPS=30` and `60` with `EL_VAR_LOG=1`: the same step at both rates, twice as often at 60. On / off
flags and list counters look like that too; leave those.

Not checked: slow motion, turrets, cover, boss fights, later levels.

## 6. Testing on the user's PC

- Capture only our own windows (PrintWindow); never screen grabs or SetForegroundWindow. Launch test
  windows with SW_SHOWNOACTIVATE and push them to HWND_BOTTOM. Set `EL_NO_MOUSE_CAPTURE=1` so a test
  run never takes the real mouse.
- Gameplay: `EL_AUTOPRESS_DELAY=8` with `WAIT:37,START,WAIT:5,A,WAIT:5,A,WAIT:5,A,WAIT:5,A,WAIT:30`
  loads the save (about 95-105 s in).
- **Never test with the user's save or controller.** Pass `--hdd` with a copy of `game/hdd`, and set
  `EL_NO_PADS=1` (their controller drives a test window even in the background). `FPS:n` writes to
  `eatlead.ini`, so put that back; `EL_FPS=n` sets the rate for one run.
- While the user is playing, link into another folder (their exe is locked and their `eatlead.ini` and
  log would be shared), run with `EL_MUTE=1`, 30 FPS and `resolution_scale = 1`.
- Steps: `HOLD:LT:t:x:y` (moves the mouse half-way through), `MOUSE:x:y`, `LOOK:RIGHT:t`, `MOVE:UP:t`, `HOLD:LT:t`, `HOLD:RT:t`, `CHEATS:n` (1 = god mode, 2 = ammo),
  `FOV:n`, `PROMPTS:n`, `SNAP` (guest memory to memsnap_N.bin, 540 MB each), `WATCH:secs:addr...`
  (write watchpoints, writers in the log), `CAMSCAN` / `CAMSCAN:PAD`, `MENU`, `EXIT`.
- Resolve `exe:` offsets with `tools/resolve_profile.py` `load_map` on `build/runtime/EatLeadRecomp.map`.

## 7. UI

- Look agreed 21 Dec 2026, from four mock-ups (`_work/mock2`, `c.html`): **an action comic**. The user
  found the slabs in a 3D blueprint city before it "just too generic" and wanted fun, alive and in
  the game's spirit. Sunburst and dots, inked boxes a little askew, sound effects, flying shells, and
  Matt with a wisecrack for every section (`kLines` in `comic.h`: three each, taking turns).
- `runtime/src/ui/comic.h` is shared by the launcher and the F1 menu; `menu3d.h` keeps the button
  prompts and the steel look of the pop-ups and the on-screen keyboard. `assets/comic/matt.png` is
  inked from the user's own icon artwork; no game art.
- The F1 menu's middle is a window onto the running game (`PageWithWindow`: the page is drawn with a
  hole), so options show their effect at once. In the launcher Matt stands there.
- Each part is laid out flat and tilted afterwards (`comic::Tilt`); the mouse is mapped back
  (`TiltMouse`, `Pick`). F1's options are ordinary ImGui, clipped flat, then tilted (`ClipAndMap`).
- F1 controller moves: `FeedPad` and `Stop()` in `gpu/xenia_bridge.cpp`. Call `Stop()` after any new
  control that isn't a `Row...` one. `EL_MENU_TRACE=1` logs the cursor. Plain ImGui text or controls on
  the options card go inside a `CardText`.
- Fonts: Bangers (sound effects, headings), Anton (title), Barlow Condensed (options, speech), all OFL with
  their licences in `assets/fonts`; Teko and Saira are the fallback and serve the pop-ups.
- Pictures: `EatLeadLauncher.exe --snapshot out.png <section> <row> [list]`.
- `keybinds.h`: buttons are named only where the game showed what they do (RB reloads, LT aims, RT shoots,
  R3 changes shoulder, Start pauses). Still to find: A, B, X, Y, LB, L3, Back and the D-pad.

## 8. Button prompts

`tools/make_prompt_icons.py` draws our own Xbox, PlayStation and keyboard / mouse sets into
`assets/hd_textures` (sheet `D9562E31FDC4F565.png` and the keyboard pictures with `layout.txt`).
`prompts.cpp` swaps them by texture hash as the GPU loads them. Checked in game on the Continue prompt.

## 9. Rules from the user

See the playbook: never commit game data or generated code; ask before pushing, before
speculative tests and before long bug chases (30 minutes); real fixes only; keep it legal (our own
drawings, font licences shipped); full release notes with every release.

## 10. Pushing

- Push `main` and the release tag only, never `--tags`.
- A new override of a guest function needs an empty twin in `ci/stub_ppc/ppc_recomp.0.cpp`, or
  GitHub's build fails to link. Check with a separate build folder:
  `cmake -S . -B ..\build_ci -G Ninja -DEL_CI_STUB=ON`.
- `patches/xenia-el.patch` is regenerated from the submodule with LF endings (check with
  `git apply --cached --check` on a clean index).
