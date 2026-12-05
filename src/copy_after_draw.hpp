// copy_after_draw.hpp - CAD1 (LR153, CopyAfterDraw=1, experiment, off by default).
//
// PD2 (LR151/LR152, Black Myth, 4x) found the shown frame drawn just before a new
// game frame's copy to the neural card starts waiting ~0.8-1 ms longer than the
// others, while only the copy runs; a drawing in the middle of the copy loses
// ~0.15 ms. CopyQueue=1 changed nothing, so it is the copy's start, not the
// cross-card gate. CAD1 holds that copy until the frame-generation drawing that
// is on the GPU (or due within a short window) has finished, so the start cannot
// land on it. The hold is bounded, and smaller when the frame has less room.
//
// The decision is kept here, free of Windows, so it can be tested.
#pragma once

namespace mgpu { namespace copy_after_draw {

enum class start
{
    now,            // nothing running or due soon: copy at once
    after_running,  // a drawing is on the GPU: copy when it has finished
    after_next      // the next drawing is due within the window: copy when it has finished
};

// sub   present-fence value of the last frame-generation drawing submitted (0 = none yet)
// done  the present fence's completed value
// due   when the next drawing is planned, in the same clock as now (0 = none known)
// now   the time now; end = now + the most the copy may be held
// win   how close the next drawing must be to wait for it
inline start decide(unsigned long long sub, unsigned long long done,
                    long long due, long long now, long long end, long long win)
{
    if (sub != 0ull && done < sub) return start::after_running;
    if (due == 0 || due - now > win || due > end) return start::now;
    return start::after_next;
}

// The most the copy may be held, in ms: the user's cap, but never so long that
// hold + copy + neural list + margin no longer fit in one real-frame interval.
// Unknown figures (0) leave the cap alone.
inline double allowed_ms(double cap_ms, double interval_ms, double copy_ms,
                         double list_ms, double margin_ms = 3.0)
{
    double a = cap_ms;
    if (interval_ms > 0.0 && list_ms > 0.0)
    {
        const double room = interval_ms - copy_ms - list_ms - margin_ms;
        if (room < a) a = room;
    }
    return a < 0.0 ? 0.0 : a;
}

}}   // namespace mgpu::copy_after_draw
