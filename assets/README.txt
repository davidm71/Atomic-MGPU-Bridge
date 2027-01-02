ATOMIC MGPU BRIDGE 3.0 - INSTALL
--------------------------------

A ReShade add-on for PCs with two NVIDIA graphics cards: the game renders on
the first card, and the second card runs DLSS Neural Rendering, frame
generation and the display. A fork of MGPU Bridge by Marcelo Guibout
(github.com/maohgad-web/Neural-coprocessor).

This is a hobby project, not a product. Games with anti-cheat and online
games are at your own risk.

WHAT YOU NEED
-------------

- Two NVIDIA graphics cards. The SECOND card runs DLSS Neural Rendering,
  which NVIDIA documents as an RTX 50-series feature (RTX 40-series has been
  reported working - an RTX 4090, in Cyberpunk 2077). USE AN RTX 50- OR
  40-SERIES CARD AS THE SECOND CARD. On a card
  that cannot run it, the driver refuses it ("FeatureNotSupported",
  0xBAD00001) and you get the picture without neural rendering. The log
  warns when no RTX 50- or 40-series card is found.

- A monitor plugged into the SECOND card. Recommended: the card that renders
  the game runs HEADLESS (no monitor at all), and your monitor hangs off the
  second card, which does the neural work, frame generation and the display.

- For HDR: turn on HDR in Windows' display settings. The picture follows each
  game's own HDR setting; HDR=1 also turns SDR games into HDR.

- ReShade 6.8.0 or newer, the version WITH ADD-ON SUPPORT (reshade.me).
  The effects-only version never loads add-ons and does not say so. If
  ReShade.log has no line saying the "Atomic MGPU Bridge" add-on was
  registered, this is why. You do not need any effect packages.

- A DirectX 12 game. DirectX 11 games are experimental (DX11=1 in mgpu.ini).
  Vulkan games are not supported.

- Your own nvngx_dlssnr.dll (the DLSS Neural Rendering module). This download
  does not include it and cannot: nothing from NVIDIA may be redistributed.
  Do not put it, or any other NVIDIA file, in a package you give to someone.

- Do not run another neural rendering add-on at the same time.

INSTALL
-------

(An installer, AtomicMGPU-Setup.exe, which does all of this for you -
including ReShade and finding your nvngx_dlssnr.dll - is available to Patreon
supporters.)

You need ReShade with add-on support (reshade.me, the "with full add-on
support" download), installed into the game first.

Everything goes in the folder that holds the game's .exe. In Steam:
right-click the game -> Manage -> Browse local files, then go down until you
see the .exe (for Unreal Engine games usually ...\<Game>\Binaries\Win64\).

When you are done it should look like this:

<the folder with the game .exe>\
    Game.exe                          the game
    dxgi.dll                          ReShade with add-on support (made by the
                                      ReShade installer; some games use
                                      d3d12.dll instead - either is fine)
    ReShade.ini                       made by ReShade on first run
    nvngx.dll_mgpu_bridge.addon64     <- from this download
    mgpu.ini                          <- from this download
    gpu1.ini                          <- from this download
    ReShade2.ini                      <- from this download
    mgpu\
        nvngx_dlssnr.dll              <- yours, NOT beside the .exe
        amd_fidelityfx_framegeneration_dx12.dll
                                      <- from this download's redist\mgpu
                                         (for AMD FSR frame generation)
        amd_fidelityfx_framegeneration_mgpu1_dx12.dll
                                      <- optional, from the separate
                                         rebuilt-AMD download (AMD 3x/4x)
    reshade-shaders\Shaders\
        mgpu_depth_tap.fx             <- from this download

1. Make a folder called mgpu beside the game's .exe and put your
   nvngx_dlssnr.dll in it. Do not leave a copy beside the .exe: some games
   load it from there onto the wrong card. The panel says INSTALL PROBLEM if
   it finds one.

   For AMD FSR frame generation, also copy
   redist\mgpu\amd_fidelityfx_framegeneration_dx12.dll from this download
   into that mgpu folder. Without it AMD frame generation is not offered;
   NVIDIA frame generation and the built-in one do not need it.

   For AMD 3x and 4x, put the rebuilt AMD library from the separate download
   (amd_fidelityfx_framegeneration_mgpu1_dx12.dll) in the same mgpu folder,
   BESIDE AMD's own DLL, not instead of it. Without it AMD runs 2x.

2. Put mgpu_depth_tap.fx in ReShade's Shaders folder (usually
   reshade-shaders\Shaders in the game folder). You do not need to enable it;
   the add-on does that. Without it the bridge never gets the game's depth
   and never starts. Check that EffectSearchPaths in ReShade.ini points at
   that folder - ReShade only loads shaders it finds there.

3. Do not rename the add-on file. Its name must contain "nvngx.dll", or the
   neural rendering module refuses to work.

4. Each game folder needs its own mgpu.ini, beside the add-on.

UPDATING FROM AN OLDER VERSION
------------------------------

Replace the add-on file, mgpu.ini and mgpu_depth_tap.fx with the ones from this
download. The new mgpu.ini resets your settings: keep a copy of the old one if
you changed any, and set those again in the panel. Leave your mgpu folder as
it is.

FIRST RUN
---------

Start the game and get into gameplay. The bridge starts by itself
(AutoArm=1) once the game is drawing a 3D scene; in a menu or a loading
screen it waits, which can take up to about a minute. That is normal.

The picture appears on the monitor plugged into the second card, in a window
on top of the game. The game keeps the keyboard and the mouse.

While it starts, a tray icon (bottom right of the taskbar) shows what it is
doing: grey waiting, amber arming, green running, red error. Hover over it
for details, click it for a menu.

Set G-SYNC to "full screen only" in the NVIDIA Control Panel.

Turn the game's own DLSS Super Resolution on (any quality mode), so the game
produces motion vectors.

For 3x or 4x frame generation, cap the game's frame rate (in the game, RTSS
or the NVIDIA Control Panel) so that game fps times the multiplier fits your
monitor - about 40 fps for 4x on a 240 Hz screen.

In a DirectX 12 game, try SendSooner=1 (in mgpu.ini, or in the panel under
Latency And Display > Copy, Queue And Late-Latch): frames reach the second card
sooner, so there is less delay. Turn it off again if the picture feels less even.
It does nothing in Cyberpunk 2077.

Recommended (needs Windows Pro): give your Windows user the right "Lock pages
in memory". Run secpol.msc, open Local Policies > User Rights Assignment >
Lock pages in memory, add your user, then restart Windows. The bridge can then
use large memory blocks for the copies between the cards, which keeps their
speed even. Without it the bridge still works, with ordinary memory. (The
installer for Patreon supporters does this step for you.)

Do not change the game's resolution while the bridge is running. Restart the
game after changing it. Changing DLSS quality or the DLSS model while playing
is fine: the bridge follows it within a second.

THE PANEL AND THE HOTKEYS
-------------------------

Home opens the ReShade overlay with the Atomic MGPU Bridge panel. Every
setting is there and is saved to mgpu.ini.

CTRL+ALT+F10        start the bridge by hand (with AutoArm=0)
CTRL+ALT+F6         hide / show the picture
CTRL+ALT+F7         view: output / input / split
CTRL+ALT+F3 / F4    move the split line left / right (SHIFT: big steps)
CTRL+ALT+F5         pick the pass the intensity keys change
CTRL+ALT+F1 / F2    intensity down / up
CTRL+ALT+H          FPS HUD
CTRL+ALT+G          frame generation on / off
CTRL+ALT+P          screenshot
CTRL+ALT+R          video recording start / stop
CTRL+ALT+B          benchmark start / stop
CTRL+ALT+W          benchmark sweep start / stop
CTRL+ALT+C / S      clock / stopwatch

All of them can be changed in the panel.

IF SOMETHING GOES WRONG
-----------------------

The picture opens on the wrong monitor: set Monitor=0 (or 1, 2...) in
mgpu.ini.

Nothing happens at all: ReShade is the effects-only version, or the add-on
was renamed.

The bridge never starts: mgpu_depth_tap.fx is missing or not in
EffectSearchPaths, or you are still in a menu.

The neural picture never appears: nvngx_dlssnr.dll is missing from the mgpu
folder.

The game freezes, stutters, or an in-game frame counter or overlay stops
updating while the neural picture is up: set GamePresentSkip=0 in mgpu.ini.
Since 3.157 the bridge skips the game's own Present while its picture covers
the game window (nobody sees those frames). A game that relies on its own
Present may not like that; 0 turns it off.

One session is rougher than usual: restart Windows and try again. Some launches
get slower memory for the copies between the cards than others.

It crashes with RivaTuner (MSI Afterburner's overlay) running: set RivaTuner's
"Application detection level" to None for that game, or close RivaTuner. If it
still crashes, turn off the Steam overlay for the game.

Edges or moving things look worse than with an older version: in the panel,
Latency And Display > Copy, Queue And Late-Latch > Depth Map > Taken from,
choose ReShade (DepthGrabFromDLSS=0 in mgpu.ini), and please report the game.

The neural picture is too strong or looks painted: lower the intensity, or
tick "Blend with the game's picture" under it in the panel and use its sliders.

You see a trace of the old scene after loading or a cut: set HistoryGate=1 in
mgpu.ini (experimental).

The game does something when you press CTRL or ALT for a hotkey: choose another
combination for that game in the panel, or press Home first - while the panel is
open the game gets no keys, and the hotkeys still work.

The game itself uses CTRL+ALT together and loses the mouse while both are held:
add HotkeyHold=2 (only 0.7 seconds) or HotkeyHoldMs=0 (only from the hotkey's
own key on) to mgpu.ini, under [MGPU].

The game's anti-cheat blocks ReShade: the bridge cannot run there. Halo:
Campaign Evolved is one such game as of December 2026.

To report a problem: set DetailedLog=1 in mgpu.ini (or tick "Detailed log" in
the panel), reproduce it, and send ReShade.log from the game folder.

LICENSE
-------

MIT - see LICENSE. The add-on and its design are Marcelo Guibout's; this
fork's changes are by davidm71.
