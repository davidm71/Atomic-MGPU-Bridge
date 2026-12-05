#pragma once
// vfg_hud_hist.hpp - LR149: when the HUD-keep mask's per-pixel history may be
// trusted. Portable (no D3D12), tested by tests/vfg_hud_hist_test.cpp.
//
// The history texture starts empty. The core pass that starts it over (reset
// flag) only counts once the list holding it is CONFIRMED to have run; a list
// that was never executed, or whose completion is unknown, leaves the history
// untrusted, so the next pass starts it over again. A reset asked for while a
// pass is pending wins over that pass's confirmation.
// LR150: only CONSECUTIVE confirmed observations count. Each pass carries its
// frame number; a pass for any frame other than the one after the last
// confirmed observation starts the history over - whatever made the gap (VFG's
// CUDA step failed, the copy list failed before the mask was recorded, the
// frames went out as plain copies, a skipped frame). missed() says outright
// that an observation did not happen.
namespace mgpu
{
namespace vfg_hud
{
struct history
{
    bool fresh = true;        // the next core pass must start the history over
    bool recorded = false;    // a pass was recorded and not yet confirmed
    bool rec_reset = false;   // ... and it started the history over
    bool have_last = false;   // LR150: last_ok holds the last confirmed observation
    unsigned long long last_ok = 0, pending = 0;   // LR150: frame numbers

    // A core pass for frame f is being recorded; returns the reset flag to give the shader.
    bool begin_pass(unsigned long long f)
    {
        if (!have_last || f != last_ok + 1ull) fresh = true;   // LR150: not the next observation
        recorded = true;
        rec_reset = fresh;
        pending = f;
        return fresh;
    }
    // The list holding the last pass: ok = it ran to completion. Returns whether
    // a pass was waiting for this (false: nothing was recorded).
    bool confirm(bool ok)
    {
        if (!recorded) return false;
        if (ok)
        {
            if (rec_reset) fresh = false;
            last_ok = pending;
            have_last = true;
        }
        else
        {
            fresh = true;
            have_last = false;
        }
        recorded = rec_reset = false;
        return true;
    }
    // LR150: an observation did not happen (no pass recorded where one was due).
    void missed()
    {
        fresh = true;
        have_last = false;
        recorded = rec_reset = false;
    }
    // Start over at the next pass (pair broken, mode change, failed frame).
    void reset()
    {
        fresh = true;
        rec_reset = false;   // a pending pass's confirmation no longer clears it
        have_last = false;
    }
    // New or released textures.
    void drop()
    {
        fresh = true;
        recorded = rec_reset = false;
        have_last = false;
    }
};
}  // namespace vfg_hud
}  // namespace mgpu
