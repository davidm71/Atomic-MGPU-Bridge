// Atomic MGPU Bridge - LR264 (CM1): how evenly frames are shown BETWEEN the game's hitches.
//
// One stall of the game makes one long gap on the screen and a few short ones after it. In the ordinary spread that hides
// everything else, so until LR263 a window with a hitch in it had no evenness at all - and a game that hitches all the time
// (whatever the add-on does) could never show that its frames also became less even.
// Left out here: a gap over 2.5 times the usual one AND over 25 ms (a hitch, not judder), and the 8 gaps after it. A usual
// gap that really changed (another cap or multiplier) is taken over after 8 such gaps in a row. One thread, arithmetic only.
#pragma once

namespace mgpu
{
struct calm_meter
{
    static constexpr double X = 2.5, MIN_MS = 25.0; static constexpr unsigned AFTER = 8u;
    double usual = 0; unsigned skip = 0, longs = 0;
    // True: this gap counts.
    bool take(double ms)
    {
        if (!(ms > 0)) return false;
        if (usual <= 0) usual = ms;
        if (ms > X * usual && ms > MIN_MS)
        {
            if (++longs >= AFTER) { usual = ms; longs = skip = 0; return true; }
            skip = AFTER; return false;
        }
        longs = 0;
        if (skip != 0u) { --skip; return false; }
        usual += (ms - usual) / 32.0;
        return true;
    }
};
}   // namespace mgpu
