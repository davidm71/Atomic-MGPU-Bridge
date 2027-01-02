# Atomic MGPU Bridge

**Version 3.0** - davidm71's fork of [maohgad-web/Neural-coprocessor](https://github.com/maohgad-web/Neural-coprocessor)
(MGPU Bridge) by Marcelo Guibout, based on its 0.2.5 release.

A ReShade add-on for PCs with two NVIDIA graphics cards. The game renders on the first
card. Each finished frame is copied whole to the second card, which runs DLSS Neural
Rendering, makes the generated in-between frames and shows the result on its own monitor.
The rendering card is left free to render, and the second card does everything else.

All credit for the original idea and design goes to the upstream project; read its README
for how the bridge works and for its disclaimers. File names (`mgpu.ini`, the add-on file)
are the same as upstream's, so existing installs keep working.

This is a hobby project, not a product. Games with anti-cheat and online games are at your
own risk.

---

## What the fork adds

**Display**
- **Picture window on top** (`DcompOverlay=0`, the default): the bridge shows the
  picture in its own window over the game, without taking the focus. The game keeps the
  keyboard and mouse, and mouse clicks on the picture are passed on to the game. The
  window gets independent flip, so **G-SYNC works** (set G-SYNC to "full screen only").
- **Automatic monitor pick** (`Monitor=auto`): the picture goes to the monitor plugged
  into the second card, even when DirectX does not report that monitor.
- **ReShade panel on the picture** (`PanelOverPicture=1`): Home opens the panel over the
  full-screen picture, and the game ignores input while it is open.
- **HDR:** the picture follows the game's own HDR setting (HDR10 or scRGB), also when it
  is switched mid-game. For SDR games, `HDR=1` turns the picture into HDR10.
- **Tray icon:** shows the bridge's status while it starts (grey waiting, amber arming,
  green running, red error) and has a menu: a status summary, arm, hide the picture,
  open the log, About, and Exit (stops the bridge; the game keeps running).
- **Overlay mode** (`DcompOverlay=1`): draws the picture onto the game's own window
  instead, also with a second display attached.

**Frame generation on the second card**
- NVIDIA DLSS frame generation (2x up to 6x) or AMD FSR 3 frame generation (2x to 4x),
  made from the game's motion vectors and depth.
- HUD-less mode (`HudLess=1`, D3D12): generated frames keep the HUD sharp.
- Dynamic multiplier and target frame rate options in the panel.

**Performance and smoothness**
- Late-latch, background staging copies and a dedicated copy queue, so frames reach the
  second card without holding up the game.
- Less delay in DirectX 12 games (`SendSooner=1`, off by default): the second card hears of each
  frame at once instead of one game frame later.
- Neural rendering at a reduced resolution with detail rebuild, and a dynamic resolution
  that drops when frame pairs start arriving late and climbs back when they don't.
- Even frame cadence when the second card cannot show every game frame.

**Tools**
- FPS HUD (`CTRL+ALT+H`), screenshots, video recording, a benchmark and a benchmark sweep
  with results written to CSV files.
- FSR 1 / NIS scaling to the monitor, HDR output, Frame Warp, colour strength.
- A Steam overlay guard and a crash catcher, so a crash in a hooked overlay does not take
  the game down.
- Every setting is in the panel (ReShade overlay, Home) and saved to `mgpu.ini`.

## What you need

- Two NVIDIA graphics cards. The second card runs DLSS Neural Rendering, which NVIDIA
  documents as an RTX 50-series feature; an RTX 4090 has been reported working (Cyberpunk 2077).
  **Use an RTX 50-series (or RTX 40-series) card as the second card.** On a card that cannot run it, the driver
  refuses it ("FeatureNotSupported", 0xBAD00001) and you get the picture without neural
  rendering; the log warns when no RTX 50- or 40-series card is found.
- A monitor plugged into the **second** card. **Recommended: the card that renders the game
  runs headless** (no monitor), and your monitor hangs off the second card, which does the
  neural work, frame generation and the display.
- For HDR, Windows HDR turned on for that monitor.
- [ReShade](https://reshade.me) 6.8.0 or newer, the version **with add-on support**.
- A DirectX 12 game. DirectX 11 games are experimental (`DX11=1`).
- Your own `nvngx_dlssnr.dll`. Nothing from NVIDIA is included in this project, and
  nothing from NVIDIA may be redistributed.

## Install

Install by hand - the steps, the folder layout and what each file is for are in `README.txt`
(INSTALL). In short, into the folder with the game's `.exe`, with ReShade (add-on support)
already installed there:

- `nvngx.dll_mgpu_bridge.addon64`, `mgpu.ini`, `gpu1.ini`, `ReShade2.ini` from this download;
- `reshade-shaders\Shaders\mgpu_depth_tap.fx` from this download;
- a `mgpu` folder holding your own `nvngx_dlssnr.dll` (never shipped) and, for AMD FSR frame
  generation, `redist\mgpu\amd_fidelityfx_framegeneration_dx12.dll` from this download. For
  AMD 3x/4x, add `amd_fidelityfx_framegeneration_mgpu1_dx12.dll` from the separate rebuilt-AMD
  download beside it (not instead of it).

An installer (`AtomicMGPU-Setup.exe`) that does all of this - ReShade included, and it finds
your `nvngx_dlssnr.dll` - is available to Patreon supporters.

## Recommended setup

1. Turn the game's own DLSS Super Resolution on (any quality mode), so the game produces
   motion vectors.
2. Use the shipped `mgpu.ini`: `DcompOverlay=0`, `Monitor=auto`, `PanelOverPicture=1`.
3. In the NVIDIA Control Panel, set G-SYNC to **full screen only**.
4. For 3x or 4x frame generation, cap the game's frame rate so that game fps times the
   multiplier fits your monitor (about 40 fps for 4x on a 240 Hz screen). Without a cap
   the second card skips game frames and motion judders.
5. Press `CTRL+ALT+H` for the HUD. NR SKIP near 0 means the second card is keeping up.
6. Give your Windows user the right **Lock pages in memory** (needs Windows Pro): run `secpol.msc`, open
   Local Policies > User Rights Assignment > Lock pages in memory, add your user, then
   restart Windows. The bridge can then use large memory blocks for the copies between the
   cards, which keeps their speed even. Without it the bridge still works, with ordinary memory.
7. In a DirectX 12 game, try `SendSooner=1` (panel: Latency And Display > Copy, Queue And
   Late-Latch). See "Less delay" below.
8. Set the game's resolution before the bridge starts; restart the game after changing it.
   Changing DLSS quality or the DLSS model while playing is fine - the bridge follows it.

## Measured

RTX 3080 Ti (render) + RTX 5060 Ti 8 GB (neural, frame generation and display), 4K 240 Hz
G-SYNC monitor, Black Myth: Wukong Benchmark Tool, game at 2560x1440, capped at 40 fps,
dynamic neural resolution settling at 66-67%. Your numbers will differ.

| Configuration | Frame-to-frame jitter | 1% low fps |
|---|---|---|
| NVIDIA frame generation 4x, picture window on top | 0.51 ms | 132 |
| NVIDIA frame generation 4x, overlay mode | 1.3-1.5 ms | 76-80 |
| AMD frame generation 4x, picture window on top | 0.77 ms | 85 |
| 3x (either), picture window on top | 0.78-0.81 ms | 103-104 |

PresentMon, picture window on top: 99.9% of frames on independent flip, 1.9 ms from
Present to screen, G-SYNC active.

**Less delay (`SendSooner=1`),** the same two cards, LR264, 4x frame generation:

| Game | Measured | Off | On |
|---|---|---|---|
| RoboCop: Rogue City - Unfinished Business, capped at 45 | until a frame reaches the second card | 27 ms | 5.5 ms |
| Black Myth: Wukong Benchmark Tool, capped at 40 | until the second card starts on a frame | 50 ms | 26 ms |

The shown frames were as even as before in both. In some games they were less even, so it is off by
default. It does nothing in Cyberpunk 2077, whose way of showing frames does not allow it. In
DirectX 11 games it measures first and switches itself on only when it helps.

**The depth map from the game's own DLSS (`DepthGrabFromDLSS=2`, automatic, the default).** In DirectX 12
games with DLSS on, the depth map is taken at the moment the game hands it to its DLSS. ReShade's, from the
end of the frame, can be empty or wrong by then. How often Temporal Stabilization had to start over in one
session, the same two cards:

| Game | ReShade's map | The game's own |
|---|---|---|
| 007 First Light | 2,296 | 2 |
| Black Myth: Wukong Benchmark Tool | 134 | 5 |

It takes about 0.05 ms per frame on the game's card. The bridge keeps checking the map and goes back to
ReShade's if the game's is not usable. `0` always uses ReShade's.

## Hotkeys

All of them can be changed in the panel's hotkey section: Ctrl and/or Alt with A-Z or F1-F12, each combination used once.

| Keys | Action |
|---|---|
| Home | ReShade overlay with the Atomic MGPU Bridge panel |
| CTRL+ALT+F10 | start the bridge by hand (with `AutoArm=0`) |
| CTRL+ALT+F6 | hide / show the picture |
| CTRL+ALT+F7 | view: output / input / split |
| CTRL+ALT+F3 / F4 | move the split line left / right (add SHIFT for big steps) |
| CTRL+ALT+F5 | pick the pass the intensity keys change |
| CTRL+ALT+F1 / F2 | intensity down / up |
| CTRL+ALT+H | FPS HUD |
| CTRL+ALT+G | frame generation on / off |
| CTRL+ALT+P | screenshot |
| CTRL+ALT+R | video recording start / stop |
| CTRL+ALT+B | benchmark start / stop |
| CTRL+ALT+W | benchmark sweep start / stop |
| CTRL+ALT+C / S | clock / stopwatch |

## If a game misbehaves

**A trace of the old scene after loading or a cut.** Set `HistoryGate=1`: neural rendering then forgets
the old picture there. Experimental, off by default.

**The game does something when you press CTRL or ALT for a hotkey.** The bridge cannot take the first key away
without taking it from the game for good. Choose another combination for that game in the panel (each game has
its own `mgpu.ini`), or press Home first: while the panel is open the game gets no keys, and the hotkeys work.

**CTRL+ALT is used by the game itself.** In games that read the keyboard directly, the bridge holds the
game's keyboard and mouse back while CTRL and ALT are both held, so that a hotkey like CTRL+ALT+H does
not also press H. Add `HotkeyHold=2` to `mgpu.ini` to do so only for 0.7 seconds when they go down
together, `HotkeyHoldMs=0` to hold back only from the hotkey itself, or `HotkeyHold=0` to switch this off.

**Rougher than usual in one session.** Frames are copied between the cards through system
memory, and some launches get slower memory than others. Restart Windows and try again; large
memory blocks are easiest to get soon after a restart.

**A crash with RivaTuner (MSI Afterburner's overlay) running.** Set RivaTuner's "Application
detection level" to None for that game, or close RivaTuner. If it still crashes, turn off the
Steam overlay for the game.

**Games with anti-cheat.** If a game's anti-cheat blocks ReShade, the bridge cannot run there.
Halo: Campaign Evolved is one such game as of December 2026.

Since 3.157 the bridge skips the game's own Present while its picture covers the game window (`GamePresentSkip=2`). If a game freezes or stutters, or an in-game frame counter or overlay stops updating, set `GamePresentSkip=0` in mgpu.ini. Games whose swap chain uses a frame-latency waitable object are left alone automatically.

**The panel key (Home) also does something in the game.** The panel opens on ReShade's overlay key, and the game still receives that key - in The Witcher 3, Home hides the HUD, so opening the panel also hid the dialogue. Rebind that action in the game's key bindings, or move the panel to a key the game does not use: in the game's `ReShade.ini` and `ReShade2.ini`, under `[INPUT]`, set `KeyOverlay=35,0,0,0` (35 = End; the numbers are key code, Ctrl, Shift, Alt). Shift + that key still opens ReShade's own menu.

**Driver reset (the picture disappears and the game is back in its own window).** If Event Viewer shows `nvlddmkm` events 13 / 153 for the neural card, set `GpuCrashInfo=1` to have the log name the GPU work that failed, and `RestartAfterReset=1` to have the bridge start again by itself a few seconds later (both off by default).

## Reporting a problem

Set `DetailedLog=1` in `mgpu.ini` (or tick "Detailed log" in the panel), reproduce the
problem, and attach `ReShade.log` from the game folder. Without it the log only holds
warnings, errors and a few setup lines.

## Building

Visual Studio 2022 and CMake:

```
cmake -B build -A x64
cmake --build build --config Release
```

The ReShade and NGX headers are fetched at the commits pinned in `VENDOR_LOCK.md`;
`.github/workflows/build.yml` does the whole build and packages the release zip.

## License and credit

MIT, as upstream. The idea of letting the game's own DLSS say when to start afresh (`HistoryGate`) is
upstream 0.4.0's; the code is new. Blending (`NrBlend`), changing what DLSS 5 adds instead of the finished
picture, is the idea of GITC Uplift by Hussain Abdullah (MIT); none of its code is used. The add-on, its design and its 0.2.5 code are Marcelo Guibout's
([maohgad-web](https://github.com/maohgad-web)). The panel over the picture
(`src/live_panel.cpp`) comes from upstream 0.4.0, where it was contributed by
[NO1950](https://github.com/NO1950). This fork's changes are by davidm71.

When a package carries [ReShade](https://reshade.me) by crosire (its add-on support build,
BSD 3-clause), the licence text ships beside it as `reshade/ReShade-LICENSE.txt`. Third-party code built into the add-on: AMD FidelityFX FSR 1 (MIT, Copyright (c) 2021
Advanced Micro Devices, Inc.) and NVIDIA Image Scaling SDK (MIT, Copyright (c) 2022 NVIDIA
CORPORATION & AFFILIATES); their license texts are in `src/third_party/fsr1/LICENSE.txt` and
`src/third_party/nis/LICENSE.txt`. See also `ACKNOWLEDGEMENTS.md` and `THIRD_PARTY.md`.

Upstream's development records (`RESULTS.md`, `METHOD.md`, `ARCHITECTURE.md`, `history/`),
which some of those files refer to, are in the upstream repository.

### Legal notes

- **Independent project.** Not affiliated with, endorsed by or supported by NVIDIA, AMD,
  Intel, any game publisher or the ReShade project. NVIDIA, GeForce, RTX, DLSS and Reflex are
  trademarks of NVIDIA Corporation; AMD, Radeon and FidelityFX are trademarks of Advanced
  Micro Devices, Inc. Names are used only to say what the software works with.
- **No vendor files included.** This repository and its releases contain no NVIDIA
  binaries (`nvngx_*.dll`, `_nvngx.dll`, model files) and no game files. You supply your
  own, from software you are licensed to use, and you are responsible for following those
  licences and the games' terms.
- **Use at your own risk.** Provided "as is" under the MIT License, with no warranty. Do not
  use it in online games or games with anti-cheat.
- **Takedown requests.** If you believe something here infringes your rights, open an
  issue or contact davidm71 on GitHub and it will be looked at promptly.
