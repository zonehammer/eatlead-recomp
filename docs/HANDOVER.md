# Eat Lead Recompiled: handover sheet

For the next agent picking this up. Started 19 Dec 2026 from a copy of Lost Planet 2 Recompiled 0.2.1
(itself built from Stranglehold, Fracture and the older ports), following the user's recomp playbook.
Nothing is pushed until the user has built and checked it.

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
- **God mode:** not found. Health was never seen changing in the var log (the tests took no damage).
- **Input:** XamInputGetState fills 0x8244BC28 (48 bytes a pad); `sub_820AE748` makes the processed
  pads at 0x824BACD0 + pad*2116. `sub_8216E468(pad, query, control)` returns a stick value (query 5
  = after the dead zone; control 1 = right X, 3 = right Y). The player's control script reads the
  right stick from lr 0x8224CBDC.

## 5. Mouse aim (unfinished)

`el_mouselook.cpp` is off for players: `options.cpp` forces `mouse_native` off for EL, so the mouse
acts as the right stick. `EL_NATIVE_LOOK_TEST=1` turns the unfinished code on in a test run.

What is known: the view is the script variables `022F 1E450004` (heading, degrees) and
`022F 7D690005` (pitch, -48..44), copied each frame into the camera layer (0x825CF480 +96 / +100,
heading - 5, written by `sub_82172020`; `sub_82172218` orbits the camera from it). Writing the
heading, pitch, `0215 1C9D0000` (relative yaw) or `033F 5C2F0007` / `37CD0008` (this frame's turn)
doesn't last: the next frame is worked out from the stick again. Memory snapshots found no other
copy of the turn (degrees, radians, sin / cos, quaternions, binary angles). The stick curve: 0.25 ->
0.311 deg a frame, 0.5 -> 0.665, 1.0 -> 3.1725 (the cap); pitch about 2.01 at full stick. The game
reads it about 40 times a second.

The user was offered: feed the stick reading the exact value for the mouse's angle (1:1 but capped
at about 127 degrees a second), or keep digging. Waiting on their answer.

## 6. Testing on the user's PC

- Capture only our own windows (PrintWindow); never screen grabs or SetForegroundWindow. Launch test
  windows with SW_SHOWNOACTIVATE and push them to HWND_BOTTOM. Set `EL_NO_MOUSE_CAPTURE=1` so a test
  run never takes the real mouse.
- Gameplay: `EL_AUTOPRESS_DELAY=8` with `WAIT:37,START,WAIT:5,A,WAIT:5,A,WAIT:5,A,WAIT:5,A,WAIT:30`
  loads the save (about 95-105 s in).
- Steps: `MOUSE:x:y`, `LOOK:RIGHT:t`, `MOVE:UP:t`, `HOLD:LT:t`, `HOLD:RT:t`, `CHEATS:n` (2 = ammo),
  `FOV:n`, `PROMPTS:n`, `SNAP` (guest memory to memsnap_N.bin, 540 MB each), `WATCH:secs:addr...`
  (write watchpoints, writers in the log), `CAMSCAN` / `CAMSCAN:PAD`, `MENU`, `EXIT`.
- Resolve `exe:` offsets with `tools/resolve_profile.py` `load_map` on `build/runtime/EatLeadRecomp.map`.

## 7. UI

- Agreed look (20 Dec 2026, from mock-ups): floating slabs, section plates on the left turned in,
  options panel on the right turned back, brown plates, gunmetal frame with bullet holes, orange
  trim, a 3D blueprint city behind. Drawer motion, no wobble. Teko and Saira Semi Condensed (OFL,
  licences in `assets/fonts`).
- `runtime/src/ui/menu3d.h` is shared by the F1 menu and the launcher (GPU-drawn,
  `launcher/gpu_window.h`). The F1 options window is clipped flat, then projected (`ClipAndMap` in
  `xenia_bridge.cpp`).
- F1 controller moves: `FeedPad` and `Stop()` in `gpu/xenia_bridge.cpp`. Call `Stop()` after any new
  control that isn't a `Row...` one. `EL_MENU_TRACE=1` logs the cursor.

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
