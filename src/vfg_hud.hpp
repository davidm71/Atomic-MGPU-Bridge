#pragma once
// ---------------------------------------------------------------------------
// vfg_hud.hpp - LR144 (VF6): the HUD-keep mask for NVIDIA VFG.
//
// THE PROBLEM
//   VFG sees only two finished pictures. HUD text and icons sit still on the
//   screen while the world moves behind them, so VFG's in-between frames
//   smear or ghost them (it guesses motion around the text).
//
// THE FIX (tried offline on saved game frames before it was built)
//   Per group of in-between frames, from the previous and the current real
//   frame:
//     1. core   - a pixel that has NOT changed for 10 frames (LR147: max RGB
//                 difference <= 3 of 255 from the frame before AND from the
//                 colour it had when it last changed, so a slow camera drift
//                 that stays under 3 per frame still adds up and drops out)
//                 AND sits on a strong edge (luminance step >= 24 of 255 to
//                 its right or lower neighbour): text, icons, HUD frames -
//                 not flat static sky or walls;
//     2. dilate - grown by 5 pixels each way (11 x 11), so the whole glyph and
//                 its outline are covered;
//     3. blur   - Gaussian (sigma 3.67), so the edge of the zone fades;
//     4. per in-between frame: zone = min(1, 1.5 x mask); there the picture
//        is the plain blend of the two real frames at that frame's time
//        (which, for a HUD that did not change, IS the HUD), elsewhere VFG's.
//   VFGHudKeep=0 (default, off - experimental), 1 on, 2 on and the kept zone
//   tinted magenta (to see what it covers). Acts only while VFG makes frames.
//
// HOW IT RUNS
//   In the small list that brings VFG's frames into the frame set (after the
//   CUDA work), instead of the plain copies: six compute passes over the
//   shared input / output buffers (raw 32-bit pixels: 10-bit RGB or 8-bit
//   RGBA/BGRA) writing the set's in-between frame textures. Its own root
//   signature, pipelines, descriptor heap, two R8 mask textures and (LR147) an
//   R32_UINT history texture (per pixel: the colour it last changed to and for
//   how many frames it has stayed), on the neural card. Holds no gpu1_context or vfg type.
// ---------------------------------------------------------------------------
#include <windows.h>
#include <d3d12.h>

#include <string>

namespace mgpu
{
namespace vfg_hud
{
enum pixel_format { PF_RGB10A2 = 0, PF_RGBA8 = 1, PF_BGRA8 = 2 };

struct params
{
    ID3D12Device *dev = nullptr;
    ID3D12GraphicsCommandList *cl = nullptr;
    ID3D12Resource *prev = nullptr, *cur = nullptr;   // raw pixel buffers (the real frames), COMMON
    ID3D12Resource *const *gen = nullptr;             // n raw pixel buffers (VFG's frames), COMMON
    ID3D12Resource *const *dst = nullptr;             // n textures, UNORDERED_ACCESS on entry and exit
    unsigned n = 0, w = 0, h = 0;
    unsigned pitch_bytes = 0;                         // row pitch of the buffers (multiple of 4)
    int fmt = PF_RGB10A2;
    bool debug = false;
    unsigned long long frame = 0;                     // LR150: the real frame this group ends at
};

// Records the mask and the n composed frames. False when it could not (not
// built, a format it cannot write): the caller then copies VFG's frames as
// they are. Bridge thread.
bool record(const params &p);

// LR149: after the list holding the last record() was executed and waited for -
// ok: it completed; false: it was never executed or its completion is unknown.
// The per-pixel history counts only from a pass confirmed to have run.
// LR150: when no pass was recorded (plain copies, or the copy failed before the
// mask), that is a missed observation and the history starts over.
void confirm(bool ok);

// LR149: the next record() starts the per-pixel history over - VFG's pair was
// broken, the generator changed, or frames were not consecutive. Bridge thread.
void reset_history();

// From stream_release. keep: the device is gone - drop, do not release.
void release(bool keep);

// Why it is not available ("" when it is). LR149: a copy, safe from any thread.
std::string why();

// Groups composed with the mask since the last call (for the 30-s log line).
unsigned long long take_groups();
}  // namespace vfg_hud
}  // namespace mgpu
