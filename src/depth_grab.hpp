// ---------------------------------------------------------------------------
// depth_grab.hpp - GD1 (LR277): the depth map taken where the game hands it to
// its own DLSS (DepthGrabFromDLSS, DirectX 12; LR281: 2, automatic, by default).
//
// WHY. The depth map has always come from ReShade at the END of the frame
// (mgpu_depth_tap.fx). 007 First Light has reused that memory by then: the map
// read flat 0.0039, NaN or 0 (logs of 2027-01-01), and the temporal stabiliser
// threw its history away on 4 of 10 frames. With Depth=0 it never did.
// The motion vectors have been taken at the DLSS call since R106; this is the
// same place for the depth.
//
// HOW. Just before the game's DLSS runs, one small compute pass on the game's
// own command list reads the depth and writes our own texture, in the size and
// format of the tap's, so nothing after it changes. The game's texture is only
// read, in the state DLSS needs it in: no barrier on it, no guessed state.
// DLSS replaces the list's pipeline state right after us, and every game that
// calls it already has to set its own again.
//
// A frame without a DLSS call, a depth that cannot be read, or anything that
// fails to build: the tap's map is used, as before.
// ---------------------------------------------------------------------------
#pragma once
#include <d3d12.h>

namespace mgpu
{
namespace depth_grab
{
int  mode();                 // DepthGrabFromDLSS in mgpu.ini: 0 ReShade's, 1 the game's, 2 (default) automatic. One load after the first call
void set_mode(int v);        // the panel: live, and written to mgpu.ini

// LR279: what is known about the values. rr: the call is Ray Reconstruction. said: 1 depth buffer, 0 distances, -1 not told.
// matrix: the game's view-to-clip matrix, 16 numbers, or null. inverted: near = 1 (the create flags).
struct about { bool rr = false; int said = -1; const float *matrix = nullptr; bool inverted = true; };

// The game's render thread, before its DLSS. Never waits. told: x, y, w, h come from the game.
void on_evaluate(ID3D12GraphicsCommandList *cl, ID3D12Resource *depth, bool told,
                 unsigned x, unsigned y, unsigned w, unsigned h, const about &what);

// LR282: how far the game's card is, by the fence the stream signals on the game's queue anyway: `handed` frames handed over,
// `done` of them finished. Only asked, never waited for. known = false: nothing is measured.
struct progress { bool known = false; unsigned long long handed = 0, done = 0; };

// Once per frame of the game, when the frame is handed over: the map to send. tap = what ReShade gave (0 none).
// list = the list the frame is handed over on; with 2 a few
// lines of both maps are copied on it now and then, and the tap's map must be in COPY_SOURCE as it is there. picture = the frame itself (its size is the map's). region = the packed size SmallDepth draws at, 0 = whole.
unsigned long long pick(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, unsigned region, bool nearest, unsigned long long tap,
                        const progress &card = progress{});

unsigned changes();          // LR282: how often the map in use changed from one source to the other, any thread

// The stream ends. gpu_done: the game's card is known to have finished every frame handed over.
void release(bool gpu_done);

const char *state();         // one line for the panel, "" when off
} // namespace depth_grab
} // namespace mgpu
