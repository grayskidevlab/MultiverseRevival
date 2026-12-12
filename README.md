<p align="center"><img src="docs/logo.png" alt="Mario Multiverse" width="600"></p>

# Mario Multiverse Revival

**Free download, open source.** The revival of neoarc's **Mario Multiverse** fan game and level editor: play, build and share Mario levels in 28 game styles on Windows, macOS, Linux, Android, 3DS, Wii U and Wii.

A preservation and reconstruction project for **Mario Multiverse** (internal name *SFMB*, by neoarc), shared publicly with neoarc's permission.
The goal: rebuild the game as clean, cross-platform C++ (Windows, **macOS**, Linux), recover what each released
build contains, and assemble an "ultimate" version with improvements, custom characters and a private revival server.

Original game © neoarc; Mario and related characters © Nintendo. This project is not affiliated with either.

## What's in it

- **New menus** that are easier and faster to navigate, with one look across every screen.
- **More options:** set the game up your way (fonts, UI size, HUD style, camera, frame rate, controls and more).
- **Play on any device:** keyboard, game pads and touch screens, on Windows, macOS, Linux, Android, 3DS, Wii U and Wii.
- **Level editor** with instant test-play, 28 game styles, online levels and the Mario Multiverse Discord levels.

## LAN co-op (desktop, experimental)

Press **F9** or open **Options → Online → LAN multiplayer** to host a two-player level on your local network.
The second player can join from **Levels → Online → LAN games**. See [LAN setup and tests](docs/lan_coop.md).

## Two built-in styles with no Mario art

**Stickman** is drawn for this project: original art and music, included in this source code.

<img src="docs/screenshots_stickman/1_meadow.png" alt="Stickman style" width="600">

**Candy Arcade** comes from neoarc's Mario Multiverse, with its own characters and look.

<img src="docs/screenshots_candy/1_candy_arcade.png" alt="Candy Arcade style" width="600">

This repository contains no Nintendo game files.

## Just want to play?

Download the ready-made game for your system (Windows, macOS, Linux, Android, 3DS, Wii U, Wii) from the project page:
**https://antonretro.com/library/mario-multiverse-revival**. No building needed.

## Build it yourself (3 steps)

This repo is **code only**. The graphics, music, sounds and levels come as one separate file, the **Graphics Pack**
(`MultiverseRevival.pak`), a free download on Google Drive:
**[Download the Graphics Pack](https://drive.google.com/file/d/1yDMqE9YnEiktQAHmmdvgMUzJaWqYM5JR/view?usp=sharing)** (a zip: unzip it).

1. **Get the code and build** (Windows: MinGW-w64 g++ + CMake + Ninja; macOS/Linux: CMake + a C++20 compiler):
   ```
   git clone https://github.com/antonretro/MultiverseRevival.git
   cd MultiverseRevival
   build.bat                      (Windows)    or    cmake -B build && cmake --build build -j
   ```
2. **Download the Graphics Pack** from the link above and unzip it.
3. **Put `MultiverseRevival.pak` next to the game** (`build\MultiverseRevival.exe`) and run it.

Left the pak in Downloads? The game finds it there and offers to move it for you. No pak at all? The game says so and has a Download button.
Updating later: pull and rebuild. The pak only needs re-downloading when the page says the data changed.

## Contributing

Pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md): the short version is fork, branch, make one fix,
run the tests (the `build/mvr_*tests` programs), add a screenshot of it working, open a PR. **Never add game art, music or levels to the
repo**: they live in the Graphics Pack.
## What's new in Beta 6

- **No more frozen loading screen.** The level-load freeze is fixed: the loading card keeps moving while a level loads, set-up errors show as a message, and a crash leaves a log file.
- **Water, lava and backgrounds** now draw like Demo 2.1, and a background that stopped short of the screen bottom now reaches it.
- **One highlight** on the hovered menu item instead of several.
- **"Let's Go" text** on the stage intro and **smooth text** so menu words stay sharp at any UI size.
- **"Only show ready levels" switch** in the level list.
- **Stages matching Demo 2.1 went from 114 to 281 Approved** in our numeric draw check, with no regressions.
- **Ground pound fixes:** gravity, no sideways drift and the landing pause now follow Demo 2.1, and it opens Message Blocks.
- **Thrown Galoombas** bounce and knock out enemies they touch.
- **Crate contents** work like Demo 2.1 (taken in, drawn behind, released when broken).
- **Koopas turn at walls, kicked shells break bricks,** and solid tile 1027 draws in the NSMBU airship theme.
- **Title screen** moves smoothly with enemies animating; new loading screen with Mario running on the bar.
- **Editor:** the Escape menu matches the rest of the game, the size no longer changes on Escape, and the View menu is shorter.
- **Piranha Plants** hide fully inside their pipe or block in all four directions.

Thanks to neoarc for the original game and for letting us share this project.

## Ground rules

- **Never commit original or copyrighted files.** That covers exes, DLLs, Nintendo-based sprites/music/sounds, neoarc's levels and themes,
  Ghidra databases and decompiled output. `.gitignore` enforces this. The game loads assets from a user-supplied copy.
- Your own art (e.g. Paintra characters) may be force-added: `git add -f path`.
- The code is public (with neoarc's OK, 2026-12-04). Game data is never uploaded here: it ships only in the Graphics Pack and the game builds.
- Mark every reconstructed function with its original address and how sure we are of it (`confirmed` / `inferred` / `guess`).

## Design decisions

- **One app, three modes** (Play / Editor / Settings) over one shared engine core. The original split into Mario.exe,
  MarioMapEditor.exe and MarioConfig.exe because the editor and config used Windows-only MFC. The rebuild drops MFC, so that reason is gone.
  Editor has instant test-play. A separate editor-only build stays possible from the same core.
- **Cross-platform from day one:** SDL2 platform layer; Windows, macOS (.app bundle, Apple Silicon), Linux, **later Android**.
  The renderer must target a GLES-compatible subset (or SDL's GPU API), so the Android port needs no rewrite. Input is abstracted so touch controls can be added.
- **Fixed 60 Hz logic** (matches the original `FrameSkipper`, interval 1/60 s), VSync by default, interpolated drawing for high-refresh displays.

## Roadmap

1. Recover: Ghidra exports of 2019 + Demo 2.1, class/struct layouts, subsystem map.
2. Core rebuild: engine core, player physics/movement, collision, level loading (`.map`/`.sfmb_map`). Goal: first level playable, checked against the original.
3. Content: enemies, items, map objects, game states; all 34 themes; convert 2019 levels.
4. Editor mode in-app, with instant test-play.
5. 2019-only features: online sharing via a private revival server, profiles, avatar painter.
6. Improvements: custom characters (Paintra), modern controls/display, new content, editor upgrades.
7. Ports: macOS polish, then Android (touch UI).
- **Full file compatibility:** levels (.map v0.9–v1.6, .sfmb_map v2.1–v2.4), sprites, themes and profiles from every
  original version must load and play exactly as in the version that made them. Each format version gets a loader plus tests
  that round-trip real files. Our own saves stay readable by the original where the format allows.
- **Faithful mode first:** physics/movement must match the original. Improvements go behind options.

## Online level server

A level-sharing server is built: upload, download, search, like and report levels as share codes. The game's LEVELS > ONLINE tab
and the editor's File > Upload level online talk to it (the address is `OnlineServer` in `config.json`, default
`https://levels.antonretro.com`). Code is in `server/` (Python stdlib + SQLite, with an nginx deploy kit in `server/deploy/`); the
API is in `docs/server_api.md`.

Status: **built, not live yet.** Until it is deployed, ONLINE shows "the level server is offline"; share levels with level codes
(LEVELS > Level codes and files). The online tab is Windows-only for now (WinHTTP); other platforms show the same offline message.

## New 3DS (homebrew)

The New 3DS is the main 3DS target (an old 3DS starts, but has too little memory for most themes). Build:

```
python -I tools/build_3ds.py --cia          # E:\mvr_3ds\MultiverseRevival.3dsx + .cia (needs build.bat's build/_deps once)
python -I tools/make_3ds_data.py --folder E:\sd   # or --zip; make_release.ps1 -N3DS makes MultiverseRevival-<ver>-3DS.zip
```

- **SD card:** `sdmc:/3ds/MultiverseRevival/` holds `MultiverseRevival.3dsx` and a **single** `MultiverseRevival.pak` (containing `data_folders.txt`, `Data/` and `Ours/`, mounted at startup by `Vfs.cpp` `mountSelf()`). **Never ship loose `Data/` files on 3DS** — loose FAT32 files incur an FS IPC round-trip per file and take 1–2 minutes to load a stage on real hardware. `make_release.ps1 -N3DS` packs `MultiverseRevival.pak` automatically. Config, saves and MyLevels are written next to it. Install `cias/MultiverseRevival.cia` with FBI for a HOME
  Menu icon. The data tool leaves out the HD `@2x` pictures and stores the few giant background layers (up to 6119 px wide) at
  1/2-1/4 size with an `MVR3DS` size note, so the game still draws them at full size.
- **Renderer:** SDL 2.30's 3DS port only draws in software, so `platform/3ds/sdl/SDL_render_n3ds.c` is a GPU (citro3d) render
  driver patched into a private copy of SDL by the build script; the game code still only calls SDL. Pictures larger than the
  GPU's 1024x1024 are split into tiles; pictures with on/off alpha are stored as RGBA5551 (half the memory).
- **Screens:** top 400x240 shows the 416x240 view 1:1 with 8 px cut on each side (menus too). Bottom: the HUD in play (no touch
  buttons: the console has real ones) and a RAM / FPS line; in the editor an 80% copy of the top screen where the
  stylus is the mouse (place, pick, menus), with the circle pad / d-pad cursor as on a pad (editor not tested yet).
- **Speed and memory:** the CIA asks for 124 MB, 804 MHz and the L2 cache (`platform/3ds/MultiverseRevival.rsf`); textures sit
  in linear memory, which gets ~45% of the app's memory (`platform/3ds/N3dsSystem.cpp`). Each level's peak RAM is appended to
  `sdmc:/3ds/MultiverseRevival/perf.txt`. Textures belong to the level's cache and are freed on level change.
- **3D:** the 3D slider gives stereoscopic depth: each backdrop layer's depth comes from its scroll ratio (fixed sky = far,
  moving with the level = the screen), Mario sits a little in front. The renderer draws the top screen and the world target
  once per eye (`SDL_N3DS_SetDepth`, `engine/render/Stereo.h`); slider at 0 = one pass. Options > 3D effect (on / off) and
  3D depth (1-5) replace Window size / Full screen on the 3DS. Costs 1-3 ms a frame; when 3D keeps a level under 60 fps it
  drops to 2D for 10 s, then 20, 40 ... (Azahar: right eye not looked at, only timed).
- **Input:** circle pad / d-pad, A/B/X/Y, L/R, ZL/ZR, Start/Select through SDL's 3DS pad mapping; touch as above.
- **Online:** the console's `httpc` + TLS (`engine/net/HttpN3ds.cpp`) with the ISRG roots added; levels.antonretro.com serves an
  RSA certificate for old consoles. A TLS failure is reported as "secure connection failed" and ONLINE shows its offline text.
- **Benchmark:** put `perf_run.txt` (`ticks=600`, then parts of level paths, one per line) in the app folder: the game plays
  them on its own and appends frame times, peak RAM and section timings (`engine/core/Prof.h`) to `perf.txt`, then quits.
  Azahar, New 3DS mode, Nov 2026: most levels 60 fps (6-12 ms a frame); the heaviest ~46 fps (NSMBWii 2-1, 21 ms, peak 43 MB
  with 32 MB of textures; Renamed/Time To Take A Piss, 21 ms with thousands of pixel-art pictures).
- Tested in Azahar only; a real New 3DS test is still to do.

## Slope art (ours)

Slopes are our own addition (45 degrees and a 2-wide gentle slope, both directions). The game builds their art at run
time from each theme's own ground tiles (`engine/assets/SlopeArt`), including the HD @2x sheets, so nothing from the
original art is stored in git. It compares the ground-top tile with the ground interior by colour:

- **Layered ground** (grass, snow, sand, a bevel cap over dirt or rock): the top layer follows the diagonal and keeps its
  outline; the dirt under it keeps its own texture, tiled under the slope line. Where the top layer runs past the slope
  tile's bottom it continues in the cell below, so it meets the lower flat ground without a dirt wall.
- **Plain ground** (SMB1-style brick or rock with no separate top layer): the ground tile is cut ("shaved") along the
  diagonal and keeps its own texture.

A theme the detection gets wrong can be forced in `kOverrides` (`engine/assets/SlopeArt.cpp`, key
`<Style>__<TileImage>`), or painted by hand: a `<Style>__<TileImage>.png` in `data/ours/slopes/` (96x16 or 96x32 with a
spill row; the six slope ids 768-773) wins over the generated sheet. `tools/gen_slopes.py` can still write editable
sheets. Check every theme at once with:

```
build/mvr_slope_art_tests --sheet <out folder> <data folder>...   # contact sheets + legend.txt
build/mvr_slope_art_tests --all <data folder>...                  # the detected kind of every tile sheet
```

## Layout

```
recovery/
  bin/        original binaries, working copies (ignored)
  tools/      pe_triage.py, sfmb_map.py (level decoder), run_ghidra.ps1, ghidra_scripts/
  reports/    phase notes: toolchain, Demo 2.1 comparison, 2019 network layer
  export/     Ghidra function lists and pseudocode (ignored)
```

## Builds analysed

| Build | Game exe | Notes |
|---|---|---|
| 0.1.0 / 0.1.1 / 5.22 / 7.8 packages | same 2019-11-17 exe (VS2017) | 5.22/7.8 need a third-party patcher (not run) |
| Demo 2.1 | 2025-08-31 (VS2022) | newest engine; online layer compiled out; 30 levels, 1 theme |

## Tools needed

Python 3 (`pip install pefile capstone dnfile msgpack`), Ghidra 12.1.x with JDK 21.
