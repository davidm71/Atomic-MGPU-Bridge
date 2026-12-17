// ---------------------------------------------------------------------------
// vfg.hpp - LR138 (VF1): NVIDIA Video Frame Generation (Maxine VFX SDK) as a
// frame generator - FrameGen=5, or standing in for the chosen generator when
// the game gives no motion vectors (VFGFallback=1). OFF by default.
//
// WHAT IT IS
//   VFG makes in-between frames from two finished pictures alone - no motion
//   vectors, no depth, no game hooks. It runs in CUDA on the neural card (RTX
//   40/50 only), from NVIDIA's VFX SDK runtime, which is NOT shipped with the
//   bridge: the user installs it (NVIDIA's own installer, or the separate VFG
//   add-on installer that makes the user accept NVIDIA's licence first).
//
// HOW IT IS WIRED (all on the bridge thread, except the one-time preparation)
//   1. In the neural stage's command list, fg_record copies the finished frame
//      (HUD included) into one of two shared D3D12 buffers (record_input).
//   2. After that list has completed, generate() runs VFG 1-3 times in CUDA
//      between the previous and this frame's buffers, each result copied into
//      its own shared output buffer, and waits for CUDA to finish.
//   3. A second small D3D12 list copies the output buffers into the set's
//      in-between frame textures (record_outputs); then the group is handed to
//      the present thread exactly like every other generator's - pacing, the
//      padding (FGPadding) and everything after are unchanged.
//   The CPU waits on each side are the synchronisation (no shared semaphores).
//
// PREPARATION
//   The first time for a size and quality mode NVIDIA's runtime builds its
//   engines, which can take minutes. That runs on the owned worker; until it is
//   done the game is shown without in-between frames, and the log says so.
//
// Frame formats: R10G10B10A2 (Unreal's) and 8-bit RGBA/BGRA, as VFG takes them.
// No NVIDIA header is used; the few SDK and CUDA declarations are our own.
// ---------------------------------------------------------------------------
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgiformat.h>

#include <string>

#include "vfg_life.hpp"   // LR139 (VF3): status, and the ownership / teardown rules

// LR139 (VF3) - LIFETIME. One owned worker prepares (requests are coalesced);
// it holds a reference to the add-on module and leaves through
// FreeLibraryAndExitThread, and nothing ever waits for it. Every wait on the
// GPU is bounded (cuStreamQuery polling); when completion cannot be confirmed,
// the whole pack - CUDA and D3D12 objects alike - is kept, never partly freed.
// The rules are in vfg_life.hpp and tested in tests/vfg_life_test.cpp.
//
// LR140 - KNOWN LIMIT: only the WAIT for the GPU is bounded. Once CUDA has
// confirmed the stream idle, the frees themselves (NvVFX_DestroyEffect,
// NvVFX_CudaStreamDestroy, cuMemFree, cuDestroyExternalMemory) are ordinary
// synchronous vendor calls with no time limit of our own; they are expected to
// return promptly on an idle stream, but a driver that hangs inside one hangs
// that teardown. Not worked around (it would mean freeing on another thread and
// abandoning it), by decision. Every CUDA call is made with the neural card's
// context current for that scope only; the calling thread's own context is put
// back afterwards.

namespace mgpu
{
namespace vfg
{
// From mgpu.ini at arm: quality 0 low / 1 medium / 2 high; path = VFGPath (a
// folder holding NVVideoEffects.dll, or empty); addon_dir with a trailing '\';
// dll_directory = VFGDllDirectory=1: NVIDIA's own way of finding its files
// (the process-wide DLL directory, set while the runtime loads and builds)
// instead of the default scoped loading.
void configure(int quality, const wchar_t *path, const wchar_t *addon_dir, bool dll_directory);

// LR200 (MF1): is NVIDIA's VFX runtime (NVVideoEffects.dll) installed where
// VFG looks for it? File checks only - nothing is loaded. After configure().
bool runtime_found();

// Can VFG take frames of this format at all?
bool format_ok(DXGI_FORMAT f);

// Want VFG ready for this device, size, format and in-between frame count
// (1-3). Cheap when already wanted; otherwise the owned worker prepares it
// (requests made meanwhile are coalesced). Bridge thread.
void prepare(ID3D12Device *dev, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned outs);

status state();
// Ready for exactly this (device, size, format, at least `outs` outputs)?
bool ready_for(ID3D12Device *dev, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned outs);
// Why the last preparation failed or VFG stopped (a copy; empty when it did not).
std::string why();

// Records the copy of `src` (in COPY_SOURCE, subresource 0) into input buffer
// `slot` (0/1). False when not ready. Bridge thread.
bool record_input(ID3D12GraphicsCommandList *cl, ID3D12Resource *src, unsigned slot);

// Runs `n` in-between frames (t = i/(n+1)) between input slots prev and cur into
// the output buffers, and waits for CUDA - 0.5 s, then (LR145) up to 2.5 s more,
// a group finished that late being skipped. If CUDA's completion
// cannot be confirmed, VFG is taken out of service for this run and its objects
// are kept. ms = the wall time. Bridge thread.
bool generate(unsigned prev_slot, unsigned cur_slot, unsigned n, double *ms);

// Records copies of output buffers 0..n-1 into dst[0..n-1] (textures in
// UNORDERED_ACCESS, left in it). Bridge thread.
// LR144 (VF6): hud 1 or 2 (VFGHudKeep) with the group's input slots: the
// HUD-keep mask (vfg_hud.hpp) composes the frames instead of the plain copies;
// if it cannot, the plain copies. The list must be waited for before the next
// call (the mask's descriptors are reused).
bool record_outputs(ID3D12GraphicsCommandList *cl, ID3D12Resource *const *dst, unsigned n,
                    int hud = 0, unsigned prev_slot = 0, unsigned cur_slot = 1, unsigned long long frame = 0);

// A D3D12 list that uses VFG's buffers did not complete (or the device is gone):
// take VFG out of service and keep its objects. Bridge thread.
void abandon(const char *why);

// Teardown. keep = completion could not be proven, or we are under the loader
// lock: everything is kept, no vendor call is made. wait_ms bounds the wait for
// a generate() in progress and for CUDA. Never waits for the worker.
void shutdown(bool keep, unsigned wait_ms);

// Counters since the last call, for the [MGPU][VFG] line (and the pack totals).
struct counters
{
    unsigned long long groups = 0, frames = 0, failed = 0;
    double ms_sum = 0.0, ms_max = 0.0;
    unsigned long long builds = 0, released = 0, kept = 0, poisoned = 0;   // since start
};
counters take_counters();   // the frame counters reset; the totals do not
}  // namespace vfg
}  // namespace mgpu
