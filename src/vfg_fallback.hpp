// vfg_fallback.hpp - LR138 (VF2): when NVIDIA VFG stands in for the chosen
// frame generator (VFGFallback=1).
//
// The built-in generator, AMD and NVIDIA DLSS frame generation all need the
// game's motion vectors. VFG makes in-between frames from two finished pictures
// alone. With VFGFallback=1 the chosen generator keeps running while it has
// motion vectors; when it has had none for `on_after` seconds in a row, VFG
// takes over, and once vectors have been back for `off_after` seconds in a row
// the chosen generator returns. A single frame either way changes nothing.
// Pure logic, no clock of its own - tested on Linux (tests/vfg_fallback_test.cpp).
#pragma once

namespace mgpu
{
namespace vfg
{
struct fallback
{
    bool active = false;          // VFG is standing in right now
    double bad_since = -1.0;      // first frame of the current run without vectors (s); -1 none
    double good_since = -1.0;     // first frame of the current run with vectors (s); -1 none
    unsigned long long switches_on = 0, switches_off = 0;

    void reset() { *this = fallback{}; }

    // One frame the generator saw: mv_ok = it had motion vectors. now_s: seconds.
    // Returns true when `active` changed with this frame.
    bool note(bool mv_ok, double now_s, double on_after = 2.0, double off_after = 5.0)
    {
        if (mv_ok)
        {
            bad_since = -1.0;
            if (good_since < 0.0) good_since = now_s;
            if (active && now_s - good_since >= off_after)
            {
                active = false;
                ++switches_off;
                return true;
            }
            return false;
        }
        good_since = -1.0;
        if (bad_since < 0.0) bad_since = now_s;
        if (!active && now_s - bad_since >= on_after)
        {
            active = true;
            ++switches_on;
            return true;
        }
        return false;
    }
    // A pause (menu, alt-tab, no frames for a while) is not evidence either way:
    // the runs start over, `active` stays as it was.
    void pause() { bad_since = -1.0; good_since = -1.0; }
};
}  // namespace vfg
}  // namespace mgpu
